// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Rollback/Challenges.h"
#include "Rollback/BootShortcut.h"
#include "Rollback/FucButtons.h"
#include "Rollback/Rollback.h"
#include "Rollback/RunAhead.h"
#include "SIO/Pad/PadTypes.h"

#include "Config.h"
#include "Host.h"
#include "IconsFontAwesome.h"
#include "GS/GS.h"
#include "ImGui/ImGuiManager.h"
#include "Memory.h"
#include "MTGS.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"
#include "common/YAML.h"

#include "fmt/format.h"
#include "imgui.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <bit>
#include <chrono>
#include <ctime>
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
	} s_known_ids[] = {{"5B", 145}, {"5C", 146}, {"2B", 148}, {"2C", 149}, {"236A", 160}, {"236B", 161}};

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

	// Recording (guarded by s_mutex unless noted): "Record a new challenge" on the mission select screen
	// starts the combo mission with a step that never matches; every combo of 2+ hits is then saved.
	static constexpr size_t RECORD_ENTRY = static_cast<size_t>(-1); // list entry for recording
	static constexpr u32 FIGHTER_SLOTS = 0x51c874;  // 10 fighter pointers, 8 bytes apart; fighter +4 = port
	static constexpr u32 FIGHTER_X = 0x460;          // position (float x, y)
	static constexpr u32 FIGHTER_HISTORY = 0x560;    // hit history: 24 move IDs, newest first, -1 = empty
	static constexpr u32 HISTORY_SLOTS = 24;
	static constexpr u32 FIGHTER_COMBO_HITS = 0x2454; // hits of the attacker's current combo, 0 = none (max 999)
	static constexpr u32 NEVER_MATCHES = 0xffff;
	static constexpr u32 MISSION_STATE = 0x51d9a8;   // bit 2: the mission no longer counts successes
	static constexpr u32 SUCCESS_COUNT = 0x51d9c0;   // successes of the mission
	static bool s_recording = false;
	static std::string s_rec_character;
	static std::vector<Step> s_rec_live;   // the combo in progress
	static std::string s_rec_message;      // last saved combo, shown on the bar
	static std::chrono::steady_clock::time_point s_rec_message_time;
	static bool s_reload = false;          // CPU thread: re-read the folder when back on the select screen
	struct RecFrame
	{
		u16 pressed = 0;     // PS2 button bits (set = pressed)
		bool right = true;   // player 1 faces right
		bool air = false;    // player 1 is in the air
	};
	static std::array<RecFrame, 128> s_rec_ring; // CPU thread
	static u64 s_rec_frame = 0;                  // CPU thread: frames recorded
	static u64 s_rec_used = 0;                   // CPU thread: first frame a new button press may come from
	static std::vector<std::pair<u32, std::string>> s_rec_seen; // CPU thread: notation per move ID this session

	// Demos (see HasDemo / SetDemo). s_demo_request/s_demo_auto/s_demo_running: s_mutex.
	static bool s_demo_request = false;   // the start challenge of challenge mode plays its demo
	static bool s_demo_auto = false;      // start it on the mission select screen without input
	static bool s_demo_running = false;   // a demo plays in the mission
	static std::atomic<bool> s_button_test{false}; // see SetButtonTest
	static std::vector<u16> s_demo_frames; // CPU thread: P1 buttons per frame from the start of the fight
	static size_t s_demo_pos = 0;
	static constexpr size_t DEMO_TAIL = 90; // frames without input after the recording (the combo's end is seen)
	static u32 s_demo_best = 0;           // highest progress the demo reached (log)
	static bool s_demo_started = false;
	static std::vector<u16> s_cap;         // CPU thread: the current attempt's buttons (for a new demo)
	static bool s_cap_active = false;
	static bool s_cap_done = false;
	static bool s_cap_prev_intro = false;  // the intro text was shown in the previous frame
	/// The mission's intro text is up and takes input: 0x80 set, not fading in (0x20), fight not running (0x10).
	static bool IntroReady(u32 flags) { return (flags & 0xb0) == 0x80; }
	static constexpr size_t MAX_DEMO_FRAMES = 7200; // 2 minutes
	static std::vector<MoveEntry> s_rec_moves;     // CPU thread: move table of the recorded character
	static void CaptureFrame();

	// Magic gauge (fighter + 0x248 maximum, + 0x24C current, floats; 3.0 = three bars). The combo missions set
	// both to 0, so supers would never come out: challenge missions keep player 1's gauge full, like practice
	// mode's MAGIC GAUGE RECOVER. Written before every frame in all challenge missions (also while recording and
	// in demos), so demos stay exact.
	static constexpr u32 FIGHTER_GAUGE_MAX = 0x248;
	static constexpr u32 FIGHTER_GAUGE = 0x24c;
	static void FillGauge()
	{
		{
			std::unique_lock lock(s_mutex);
			if (!s_pending_set || !s_installed)
				return;
		}
		for (u32 i = 0; i < 10; i++)
		{
			const u32 f = memRead32(FIGHTER_SLOTS + i * 8);
			if (!f || memRead32(f + 4) != 0)
				continue;
			u32 max = memRead32(f + FIGHTER_GAUGE_MAX);
			if (std::bit_cast<float>(max) < 1.0f)
			{
				max = std::bit_cast<u32>(3.0f);
				memWrite32(f + FIGHTER_GAUGE_MAX, max);
			}
			memWrite32(f + FIGHTER_GAUGE, max);
			return;
		}
	}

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
	// The data folder: next to the program in the Windows package (portable), ~/.config/Mawarunco on Linux.
	return Path::Combine(EmuFolders::DataRoot, "challenges");
}

const std::vector<Challenges::MarkerInfo>& Challenges::Markers()
{
	static const std::vector<MarkerInfo> markers = {
		{"jc", "jump cancel"},
		{"djc", "double jump cancel"},
		{"sj", "super jump"},
		{"ff", "fast fall (hold down in the air)"},
		{"tkc", "tiger knee cancel"},
		{"r", "reflect / cancel"},
		// Lower case only: "ABC" (upper case) stays a move with all three buttons.
		{"abc", "activation (A+B+C)"},
	};
	return markers;
}

bool Challenges::IsMarker(std::string_view input)
{
	Notation n;
	return ParseInput(input, &n) && !n.marker.empty();
}

namespace Challenges
{
	/// Steps the game checks (moves, not the extra notation).
	static size_t CheckedSteps(const Challenge& c)
	{
		return static_cast<size_t>(std::count_if(c.steps.begin(), c.steps.end(), [](const Step& st) { return st.id != 0; }));
	}
} // namespace Challenges

bool Challenges::ParseInput(std::string_view input, Notation* out)
{
	Notation n;
	// Extra notation is lower case ("jc"): "jC" is a jump C, not a jump cancel.
	const std::string_view stripped = StringUtil::StripWhitespace(input);
	for (const MarkerInfo& m : Markers())
	{
		if (stripped == m.input)
		{
			n.marker = StringUtil::toUpper(stripped);
			*out = std::move(n);
			return true;
		}
	}
	std::string s = StringUtil::toUpper(stripped);
	if (s.starts_with("J.") || s.starts_with("J"))
	{
		n.jump = true;
		s.erase(0, s.starts_with("J.") ? 2 : 1);
	}
	// Buttons at the end: one or more of A, B, C (weak, medium, strong) pressed together (6AB is a throw), kept
	// in A B C order. Files from before v0.5 used L, M, H: read as A, B, C.
	while (!s.empty())
	{
		char b = s.back();
		if (b == 'L')
			b = 'A';
		else if (b == 'M')
			b = 'B';
		else if (b == 'H')
			b = 'C';
		if (b != 'A' && b != 'B' && b != 'C')
			break;
		if (n.buttons.find(b) != std::string::npos)
			return false;
		n.buttons.insert(n.buttons.begin(), b);
		s.pop_back();
	}
	if (n.buttons.empty())
		return false;
	std::sort(n.buttons.begin(), n.buttons.end());
	for (const char c : s)
	{
		if (c < '1' || c > '9')
			return false;
		if (c != '5')
			n.directions += c;
	}
	if (n.directions.size() > 8)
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
		if (file == "moves.yaml" || file == "demos.yaml")
			continue; // data files, not challenges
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
		// One challenge (a map with name, description, difficulty, steps).
		auto parse_one = [&](const ryml::ConstNodeRef ch, const std::string& character, int index) {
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
				return;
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
					problem(where, fmt::format("step {}: input '{}' is not numpad notation like 5B, 2C, 236A or j.C "
					                           "(or jc, djc, sj, ff, tkc, r, abc)", step_no, step.input));
					ok = false;
					break;
				}
				if (!n.marker.empty())
				{
					// Extra notation: shown, not checked (no move ID).
					step.id = 0;
					c.steps.push_back(std::move(step));
					continue;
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
						n.directions.empty() ? std::string("5") : n.directions, n.buttons);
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
				return;
			if (const size_t checked = CheckedSteps(c); checked == 0 || checked > MAX_CHALLENGE_STEPS)
			{
				problem(where, fmt::format("a challenge has 1 to {} moves (plus jc, djc, sj, ff, tkc, r, abc)", MAX_CHALLENGE_STEPS));
				return;
			}
			result.push_back(std::move(c));
		};
		const ryml::ConstNodeRef root = tree->crootref();
		const bool by_character = root.is_map() && root.has_child("characters") && root["characters"].is_map();
		const bool flat = root.is_map() && root.has_child("challenges") && root["challenges"].is_seq();
		if (!by_character && !flat)
		{
			problem({}, "expected 'characters:' with one entry per character (or 'challenges:' with a list)");
			continue;
		}
		if (by_character)
		{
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
					parse_one(ch, character, ++index);
			}
		}
		if (flat)
		{
			// Flat form (recorded.yaml): every entry names its character.
			int index = 0;
			for (const ryml::ConstNodeRef ch : root["challenges"].children())
			{
				index++;
				std::string who;
				if (ch.is_map() && ch.has_child("character") && ch["character"].has_val())
					who.assign(ch["character"].val().str, ch["character"].val().len);
				const std::string character = FindCharacter(who);
				if (character.empty())
				{
					problem(fmt::format("entry {}", index), fmt::format("unknown character '{}'", who));
					continue;
				}
				parse_one(ch, character, index);
			}
		}
	}
	MarkFollowUps(result);
	return result;
}

std::string Challenges::ShippedPortraitFile(const std::string& character)
{
	return Path::Combine(Path::Combine(EmuFolders::Resources, "portraits"), character + ".png");
}

std::string Challenges::PortraitFile(const std::string& character)
{
	return Path::Combine(Path::Combine(EmuFolders::DataRoot, "portraits"), character + ".png");
}

void Challenges::SavePortrait()
{
	const u32 chr_id = memRead32(CHARACTER);
	for (const Character& c : s_characters)
	{
		if (c.id != chr_id)
			continue;
		std::string path = PortraitFile(c.name);
		FileSystem::EnsureDirectoryExists(std::string(Path::GetDirectory(path)).c_str(), true);
		Console.WriteLn(fmt::format("Challenge: portrait of {}", c.name));
		MTGS::RunOnGSThread([path = std::move(path)]() { GSQueueSnapshot(path, 0); });
		return;
	}
}

std::string Challenges::PortraitScript()
{
	// Saber's mission select screen, then the next character (right) until every one came by (right goes
	// through the 17 characters in turn, measured 2026-12-08).
	std::string s = BootScript(s_characters.front().name);
	for (size_t i = 0; i + 1 < s_characters.size(); i++)
		s += " w120 portrait RIGHT w60";
	return s + " w120 portrait";
}

std::string Challenges::BootScript(const std::string& character, int menu_downs)
{
	const Character* chr = nullptr;
	for (const Character& c : s_characters)
	{
		if (character == c.name)
			chr = &c;
	}
	if (!chr)
		return {};
	// Main menu -> MISSION (7 down; PRACTICE is 5) -> character select with the cursor on Saber.
	std::string s = BootShortcut::MenuScript(menu_downs);
	if (chr->row == 1)
		s += " DOWN w40";
	// The cursor stops on "random" (top row, column 4) like on a character (measured 2026-12-02).
	const int presses = static_cast<int>(chr->col) - 3;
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
	s_recording = false;
	s_rec_live.clear();
	s_demo_request = s_demo_auto = s_demo_running = false;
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
	s_recording = false;
	s_rec_live.clear();
	s_demo_request = s_demo_auto = s_demo_running = false;
	s_button_test.store(false, std::memory_order_relaxed);
}

void Challenges::StartRecording(const std::string& character)
{
	Challenge rec;
	rec.character = character;
	rec.name = "Recording";
	rec.steps.push_back(Step{"5B", NEVER_MATCHES});
	SetPending(rec);
	std::unique_lock lock(s_mutex);
	s_recording = true;
	s_rec_character = character;
	s_rec_live.clear();
}

namespace Challenges
{
	static float ReadEEFloat(u32 addr)
	{
		return std::bit_cast<float>(memRead32(addr));
	}

	/// Numpad digit of the directions held in a recorded frame, relative to where player 1 faces.
	static int Numpad(const RecFrame& f)
	{
		const bool up = f.pressed & (1u << 12), down = f.pressed & (1u << 14);
		const bool right = f.pressed & (1u << 13), left = f.pressed & (1u << 15);
		const bool fwd = f.right ? right : left, back = f.right ? left : right;
		const int v = up ? 1 : (down ? -1 : 0);
		const int h = fwd ? 1 : (back ? -1 : 0);
		return 5 + h + 3 * v;
	}

	/// Notation for the hit that just appeared: the newest attack button press not used yet, the motion before
	/// it and whether player 1 was in the air. A hit without a new press (a multi-hit move) repeats the last.
	static std::string GuessInput(const std::vector<Step>& live)
	{
		static constexpr u8 bits[FucButtons::NUM_BUTTONS] = {7, 4, 5, 6, 2, 0, 3, 1}; // square .. R2
		static constexpr char letters[3] = {'A', 'B', 'C'};
		const FucButtons::Layout& layout = FucButtons::GetLocal();
		u16 masks[3] = {};
		for (u32 a = 0; a < 3; a++)
		{
			const u32 b = FucButtons::ButtonForAction(layout, a + 1);
			masks[a] = (b < FucButtons::NUM_BUTTONS) ? static_cast<u16>(1u << bits[b]) : 0;
		}
		u64 press = UINT64_MAX;
		char letter = 0;
		for (u64 back = 0; back < 45 && back < s_rec_frame; back++)
		{
			const u64 f = s_rec_frame - 1 - back;
			if (f < s_rec_used)
				break;
			const u16 cur = s_rec_ring[f % s_rec_ring.size()].pressed;
			const u16 prev = (f > 0) ? s_rec_ring[(f - 1) % s_rec_ring.size()].pressed : 0;
			for (u32 a = 0; a < 3; a++)
			{
				if (masks[a] && (cur & masks[a]) && !(prev & masks[a]))
				{
					press = f;
					letter = letters[a];
				}
			}
			if (press != UINT64_MAX)
				break;
		}
		if (press == UINT64_MAX)
			return live.empty() ? std::string("5B") : live.back().input;
		// Directions only count from the previous attack press on (older ones belong to the previous move).
		const u64 since = s_rec_used;
		s_rec_used = press + 1;

		// Motion: its digits in order in the frames before the press, the last one at most 8 frames before
		// it, the whole motion within 15 frames (5-digit motions) or 20 frames (shorter ones).
		const auto matches = [&](std::string_view m) {
			const u64 limit = (m.size() >= 5) ? 15 : 20;
			const u64 first = std::max<u64>(since, (press >= limit) ? press - limit : 0);
			size_t pos = m.size();
			for (u64 f = press + 1; f-- > first;)
			{
				const char d = static_cast<char>('0' + Numpad(s_rec_ring[f % s_rec_ring.size()]));
				if (d != m[pos - 1])
					continue;
				if (pos == m.size() && press - f > 8)
					return false;
				if (--pos == 0)
					return true;
			}
			return false;
		};
		std::string motion;
		for (const char* m : {"41236", "63214", "623", "236", "214", "421", "22"})
		{
			if (matches(m))
			{
				motion = m;
				break;
			}
		}
		const RecFrame& at = s_rec_ring[press % s_rec_ring.size()];
		const int digit = Numpad(at);
		// In the air a held direction does not change a normal (j.9A and j.A are the same move).
		std::string dirs = !motion.empty() ? motion : (at.air ? std::string() : std::string(1, static_cast<char>('0' + digit)));
		return fmt::format("{}{}{}", at.air ? "j." : "", dirs, letter);
	}

	static void SaveRecording(const std::string& character, const std::vector<Step>& steps)
	{
		const std::string folder = Folder();
		FileSystem::EnsureDirectoryExists(folder.c_str(), false);
		const std::string path = Path::Combine(folder, "recorded.yaml");
		std::string text;
		if (!FileSystem::FileExists(path.c_str()))
		{
			text = "# Combos recorded in Mawarunco (mission select: \"Record a new challenge\").\n"
			       "# Rename them, add a description and difficulty, or fix an input; the ids are what the game checks.\n"
			       "version: 1\nchallenges:\n";
		}
		const std::time_t now = std::time(nullptr);
		std::tm tm = {};
#ifdef _WIN32
		localtime_s(&tm, &now);
#else
		localtime_r(&now, &tm);
#endif
		char stamp[32];
		std::strftime(stamp, sizeof(stamp), "%m-%d %Hh%Mm%Ss", &tm);
		text += fmt::format("  - character: {}\n    name: Recorded {}\n    description: Recorded combo, {} hits\n    steps:\n",
			character, stamp, steps.size());
		std::string shown;
		for (const Step& st : steps)
		{
			text += fmt::format("      - input: {}\n        id: {}\n", st.input, st.id);
			shown += (shown.empty() ? "" : " ") + st.input;
		}
		std::FILE* fp = FileSystem::OpenCFile(path.c_str(), "ab");
		if (!fp)
		{
			Host::AddIconOSDMessage("ChallengeRecord", ICON_FA_TRIANGLE_EXCLAMATION, "Challenge: cannot write recorded.yaml.", 6.0f);
			return;
		}
		std::fwrite(text.data(), 1, text.size(), fp);
		std::fclose(fp);
		Console.WriteLn(fmt::format("Challenge: recorded {} ({} hits): {}", character, steps.size(), shown));
		Host::AddIconOSDMessage("ChallengeRecord", ICON_FA_FLOPPY_DISK,
			fmt::format("Challenge saved: {} hits ({}). It is in the list on the mission select screen.", steps.size(), shown), 6.0f);
		std::unique_lock lock(s_mutex);
		s_rec_message = fmt::format("SAVED  {} hits", steps.size());
		s_rec_message_time = std::chrono::steady_clock::now();
	}

	/// Notation for a move: the one a challenge file already uses for this character and ID (so a corrected
	/// file fixes later recordings), else the one this session used first, else the guess.
	static std::string KnownInput(const std::string& character, u32 id, u32 previous_id, std::string guess)
	{
		// A follow-up of the move before first (Saber's B after 214X has the ID of 236A), then a move of its own.
		for (const MoveEntry& m : s_rec_moves)
		{
			if (m.id == id && !m.unsure && std::find(m.after.begin(), m.after.end(), previous_id) != m.after.end())
				return m.input;
		}
		for (const MoveEntry& m : s_rec_moves)
		{
			if (m.id == id && !m.unsure && m.after.empty())
				return m.input;
		}
		{
			std::unique_lock lock(s_mutex);
			for (const Challenge& c : s_all)
			{
				if (c.character != character)
					continue;
				for (const Step& st : c.steps)
				{
					if (st.id == id && !st.input.empty())
						return st.input;
				}
			}
		}
		for (const auto& [seen_id, input] : s_rec_seen)
		{
			if (seen_id == id)
				return input;
		}
		s_rec_seen.emplace_back(id, guess);
		return guess;
	}

	/// True if player 1 faces right on screen. Fighter + 0x484 is the facing angle in the world (-0x4000:
	/// towards -x, +0x4000: towards +x; it turns with the game's own side switch). The stage's world x axis
	/// can point either way relative to the camera (practice: P1 starts on the left at x = +1; missions:
	/// the other way), so the screen direction of +x is taken from the start (P1 on the left) and corrected
	/// from player 1 walking: on the ground, holding only left or right, no button pressed for a while
	/// (moves can travel against the held direction), moving at walking speed for several frames.
	static constexpr u32 FIGHTER_ANGLE = 0x484;
	static float s_right_sign = 0.0f; // +1: screen right is +x, -1: -x, 0: not known yet
	static float s_facing_prev_x = 0.0f;
	static int s_facing_votes = 0;
	static u32 s_facing_quiet = 0;    // frames since the last button press
	static u16 s_facing_prev_pressed = 0;
	static bool FacingRight(u32 p1, u32 p2, u16 pressed, bool air)
	{
		const float x1 = ReadEEFloat(p1 + FIGHTER_X), x2 = ReadEEFloat(p2 + FIGHTER_X);
		if (s_right_sign == 0.0f)
		{
			s_right_sign = (x2 >= x1) ? 1.0f : -1.0f;
			s_facing_prev_x = x1;
			s_facing_votes = 0;
			s_facing_quiet = 0;
		}
		const u16 buttons = pressed & 0x0fff; // all but the d-pad
		s_facing_quiet = (buttons & ~s_facing_prev_pressed) ? 0 : s_facing_quiet + 1;
		s_facing_prev_pressed = buttons;
		const bool right = (pressed & (1u << 13)) != 0, left = (pressed & (1u << 15)) != 0;
		const float dx = x1 - s_facing_prev_x;
		s_facing_prev_x = x1;
		if (!air && right != left && s_facing_quiet >= 40 && std::fabs(dx) > 0.003f && std::fabs(dx) < 0.08f)
		{
			const float sign = ((dx > 0.0f) == right) ? 1.0f : -1.0f;
			s_facing_votes = (sign == s_right_sign) ? 0 : s_facing_votes + 1;
			if (s_facing_votes >= 8)
			{
				s_right_sign = sign;
				s_facing_votes = 0;
			}
		}
		const s32 angle = static_cast<s32>(memRead32(p1 + FIGHTER_ANGLE));
		const float world = (angle < 0) ? -1.0f : 1.0f;
		return world == s_right_sign;
	}

	// Combo tracking. The game's hit history (fighter + 0x560) holds only the last 24 moves: a new move is shifted
	// in at the front and the oldest falls out (FUN_0019e550); the game clears it when the combo ends. Mawarunco
	// follows it every frame and keeps the whole combo, so a challenge can be longer than 24 moves. The game itself
	// gets a step that never matches and Mawarunco checks the combo (CheckClear). CPU thread.
	// Not detectable: a move that repeats while all 24 entries already hold that same move (nothing changes).
	// A move enters the history when it starts, hit or not (measured: 214B's projectile hits 33 frames later, a
	// 5-hit 623A is one entry). So a move only counts once a hit of the combo follows it: the combo's hit counter
	// (fighter + 0x2454) changes while the move is in the history (also in the frame it appears: a trap enters
	// when it goes off). That leaves out moves that whiff inside a combo, and the last move of a challenge must
	// connect before it clears. A projectile still counts when it hits after the next move started (a hit
	// confirms all moves up to it).
	static std::array<u32, HISTORY_SLOTS> s_trk_prev = [] {  // history seen in the last frame
		std::array<u32, HISTORY_SLOTS> a;
		a.fill(0xffffffffu);
		return a;
	}();
	static u32 s_trk_fighter = 0;
	static std::vector<u32> s_started;                 // moves of the combo in progress that started, oldest first
	static size_t s_confirmed = 0;                     // leading moves of s_started that a hit followed
	static s32 s_trk_hits = INT32_MAX;                 // combo hit counter in the last frame (MAX = not read yet)
	static std::array<u32, HISTORY_SLOTS> s_trk_logged = {}; // history at the last diagnosis line
	static std::vector<u32> s_combo;                   // the combo in progress: the confirmed moves, oldest first
	static std::vector<u32> s_check_ids;               // the installed challenge's moves
	static std::atomic<u32> s_progress{0};             // leading moves of the challenge done (for the bar)
	static u32 s_test_progress = 0;                    // button test: moves of the challenge seen so far

	static void ResetTracking()
	{
		s_trk_prev.fill(0xffffffffu);
		s_trk_fighter = 0;
		s_started.clear();
		s_confirmed = 0;
		s_trk_hits = INT32_MAX;
		s_combo.clear();
		s_test_progress = 0;
		s_progress.store(0, std::memory_order_relaxed);
	}

	static void TrackCombo()
	{
		// Player 1's fighter from the fighter slots (port 0), as the move log does. 0x5240b4 is not player 1: it
		// points to other objects for some frames (Caster's 623A and 214B), which dropped the whole combo.
		u32 fighter = 0;
		for (u32 i = 0; i < 10 && !fighter; i++)
		{
			const u32 f = memRead32(FIGHTER_SLOTS + i * 8);
			if (f && memRead32(f + 4) == 0)
				fighter = f;
		}
		if (!fighter)
			return;
		std::array<u32, HISTORY_SLOTS> h;
		for (u32 i = 0; i < HISTORY_SLOTS; i++)
			h[i] = memRead32(fighter + FIGHTER_HISTORY + i * 4);
		if (fighter != s_trk_fighter)
		{
			ResetTracking();
			s_trk_fighter = fighter;
		}
		// Empty slots are -1; before the fight they can still be 0 (no move has ID 0).
		auto valid_count = [](const std::array<u32, HISTORY_SLOTS>& a) {
			size_t n = 0;
			while (n < a.size() && static_cast<s32>(a[n]) > 0)
				n++;
			return n;
		};
		const size_t n = valid_count(h);
		const size_t pn = valid_count(s_trk_prev);
		size_t kept = s_started.size(); // confirmed moves that are still in the combo after this frame
		std::vector<u32> fresh;         // moves that started in this frame, oldest first (button test)
		auto push_newest = [&](size_t count) {
			for (size_t j = count; j-- > 0;)
			{
				s_started.push_back(h[j]);
				fresh.push_back(h[j]);
			}
		};
		if (n == 0)
		{
			s_started.clear();
			kept = 0;
		}
		else if (h != s_trk_prev)
		{
			// Shifted by k: the k newest entries are new, the rest is the previous history moved back.
			size_t shift = 0;
			for (size_t k = 1; k <= n && shift == 0; k++)
			{
				if (n != std::min(pn + k, h.size()))
					continue;
				bool same = true;
				for (size_t i = 0; i + k < n && same; i++)
					same = (h[i + k] == s_trk_prev[i]);
				if (same)
					shift = k;
			}
			if (shift > 0)
			{
				push_newest(shift);
			}
			else if (n == pn && std::equal(h.begin() + 1, h.begin() + n, s_trk_prev.begin() + 1))
			{
				// The newest entry changed in place.
				if (s_started.empty())
					s_started.push_back(h[0]);
				else
					s_started.back() = h[0];
				fresh.push_back(h[0]);
			}
			else if (n < pn)
			{
				// Cleared and a new combo started in the same frame.
				s_started.clear();
				kept = 0;
				push_newest(n);
			}
			else
			{
				// Anything else: keep what fell out of the history before, take the history as it is now.
				s_started.resize(s_started.size() >= pn ? s_started.size() - pn : 0);
				kept = s_started.size();
				push_newest(n);
				fresh.assign(1, h[0]); // only the newest is surely new
			}
		}
		s_trk_prev = h;

		// A hit of the combo confirms every move up to now, also one that appeared in this frame: a trap (Caster's
		// 22C) enters the history when it goes off, in the same frame as its hit. Any change of the counter to a
		// value above 0 is a hit (not only a rise: should the game restart the count inside a combo, the hit
		// still counts).
		s_confirmed = std::min(s_confirmed, kept);
		const s32 hits = static_cast<s32>(memRead32(fighter + FIGHTER_COMBO_HITS));
		const bool hit = (s_trk_hits != INT32_MAX && hits > 0 && hits != s_trk_hits);
		if (hit)
			s_confirmed = s_started.size();
		// Diagnosis (challenge running): every change of the history or the counter, for the emulog.
		if (!s_check_ids.empty() && (h != s_trk_logged || hits != s_trk_hits))
		{
			Console.WriteLn(fmt::format("Challenge: track h={} {} {} {} hits={}{} started={} confirmed={} p1={:08x}",
				static_cast<s32>(h[0]), static_cast<s32>(h[1]), static_cast<s32>(h[2]), static_cast<s32>(h[3]), hits,
				hit ? " HIT" : "", s_started.size(), s_confirmed, fighter));
			s_trk_logged = h;
		}
		s_trk_hits = hits;
		if (s_started.size() > MAX_CHALLENGE_STEPS + HISTORY_SLOTS)
		{
			const size_t drop = s_started.size() - MAX_CHALLENGE_STEPS;
			s_started.erase(s_started.begin(), s_started.begin() + drop);
			s_confirmed -= std::min(s_confirmed, drop);
		}
		if (s_combo.size() != s_confirmed || !std::equal(s_combo.begin(), s_combo.end(), s_started.begin()))
			s_combo.assign(s_started.begin(), s_started.begin() + s_confirmed);

		if (s_button_test.load(std::memory_order_relaxed))
		{
			// Each started move that is the next step advances; other moves are ignored. Done: the first step
			// starts the run again.
			for (const u32 id : fresh)
			{
				if (s_check_ids.empty())
					break;
				if (s_test_progress >= s_check_ids.size() && id == s_check_ids[0])
					s_test_progress = 1;
				else if (s_test_progress < s_check_ids.size() && id == s_check_ids[s_test_progress])
					s_test_progress++;
			}
			s_progress.store(s_test_progress, std::memory_order_relaxed);
			return;
		}
		u32 progress = 0;
		while (progress < s_combo.size() && progress < s_check_ids.size() && s_combo[progress] == s_check_ids[progress])
			progress++;
		s_progress.store(progress, std::memory_order_relaxed);
	}

	/// One frame of the recording mission: keeps the inputs, follows player 1's hit history.
	static void RecordFrame()
	{
		u32 p1 = 0, p2 = 0;
		for (u32 i = 0; i < 10; i++)
		{
			const u32 f = memRead32(FIGHTER_SLOTS + i * 8);
			if (!f)
				continue;
			const u32 port = memRead32(f + 4);
			if (port == 0 && !p1)
				p1 = f;
			else if (port == 1 && !p2)
				p2 = f;
		}
		if (!p1 || !p2)
			return;
		// What the game sees: the injected input while a boot shortcut drives the game, else the controller.
		const Rollback::PadInput in = Rollback::IsInputInjectionActive() ? Rollback::GetInput(0) : Rollback::CaptureLocalInput(0);
		RecFrame rf;
		rf.pressed = static_cast<u16>(~in.buttons);
		static constexpr int STICK = 64; // left stick counts as a direction beyond this deflection
		if (in.lx < Pad::ANALOG_NEUTRAL_POSITION - STICK)
			rf.pressed |= 1u << 15;
		if (in.lx > Pad::ANALOG_NEUTRAL_POSITION + STICK)
			rf.pressed |= 1u << 13;
		if (in.ly < Pad::ANALOG_NEUTRAL_POSITION - STICK)
			rf.pressed |= 1u << 12;
		if (in.ly > Pad::ANALOG_NEUTRAL_POSITION + STICK)
			rf.pressed |= 1u << 14;
		rf.right = FacingRight(p1, p2, rf.pressed, std::fabs(ReadEEFloat(p1 + FIGHTER_X + 4)) > 0.02f);
		rf.air = std::fabs(ReadEEFloat(p1 + FIGHTER_X + 4)) > 0.02f;
		s_rec_ring[s_rec_frame % s_rec_ring.size()] = rf;
		s_rec_frame++;

		// The combo as TrackCombo follows it (any length).
		std::vector<Step> live;
		std::string character;
		{
			std::unique_lock lock(s_mutex);
			live = s_rec_live;
			character = s_rec_character;
		}
		const auto same_id = [](const Step& st, u32 id) { return st.id == id; };
		bool changed = false;
		const bool continues = s_combo.size() >= live.size() && std::equal(live.begin(), live.end(), s_combo.begin(), same_id);
		if (!continues)
		{
			if (!live.empty() && s_combo.size() == live.size() && std::equal(live.begin(), live.end() - 1, s_combo.begin(), same_id))
			{
				// The newest move changed in place: take the new one.
				live.pop_back();
			}
			else
			{
				// The combo ended (the game clears the history): keep it if it had at least two hits.
				if (live.size() >= 2)
					SaveRecording(character, live);
				if (live.size() >= 2)
					s_reload = true;
				live.clear();
			}
			changed = true;
		}
		for (size_t j = live.size(); j < s_combo.size(); j++)
		{
			live.push_back(Step{KnownInput(character, s_combo[j], live.empty() ? 0u : live.back().id, GuessInput(live)), s_combo[j]});
			Console.WriteLn(fmt::format("Challenge: hit {} ({})", s_combo[j], live.back().input));
			changed = true;
		}
		if (changed)
		{
			std::unique_lock lock(s_mutex);
			s_rec_live = std::move(live);
		}
	}
} // namespace Challenges

namespace Challenges
{
	/// The game clears a combination only if, while the last hit is in the history, the fighter's current move
	/// (+0x200) is already the last step; for a combo that ends in a middle stage of a special (Saber's 236B
	/// stage 2) that never happens. So Mawarunco clears it as soon as the history holds exactly the steps, the
	/// way FUN_0037c170 does: success count + 1, condition flag 2, hit count + 1 and done when it reaches the target.
	static void CheckClear()
	{
		bool active;
		{
			std::unique_lock lock(s_mutex);
			active = s_pending_set && s_installed && !s_recording;
		}
		if (!active || s_button_test.load(std::memory_order_relaxed) || memRead32(COND0_CHECK) != COMBINATION_CHECK || (memRead32(COND0) & 3) != 0 ||
			(memRead32(MISSION_STATE) & 2) != 0)
			return;
		// The whole combo (TrackCombo) must be exactly the challenge's moves.
		if (s_check_ids.empty() || s_combo != s_check_ids)
			return;
		memWrite32(SUCCESS_COUNT, memRead32(SUCCESS_COUNT) + 1);
		u32 flags = memRead32(COND0) | 2;
		const s32 target = static_cast<s32>(memRead32(COND0 + 0x10));
		const s32 count = static_cast<s32>(memRead32(COND0 + 0x0c)) + 1;
		if (target >= 0)
		{
			memWrite32(COND0 + 0x0c, static_cast<u32>(count));
			if (count >= target)
				flags |= 1;
		}
		memWrite32(COND0, flags);
		Console.WriteLn("Challenge: cleared.");
	}
} // namespace Challenges

namespace Challenges
{
	// Move log (hotkey, default F7): for every attack button press, a line in logs/movelog.txt with the
	// character, the directions before it (relative to facing, with frame counts), the buttons, ground or air,
	// and the move IDs that hit. Used to build the move ID -> notation table from a player's own inputs.
	static std::atomic<bool> s_move_log{false};
	static bool s_move_log_running = false; // CPU thread: state the frames below were set up for
	static u32 s_move_log_count = 0;        // hit history entries seen
	static u64 s_ml_frame = 0;
	static u32 s_ml_lines = 0;
	static std::array<RecFrame, 128> s_ml_ring;
	struct MoveEvent
	{
		u64 frame = 0;            // the attack press
		std::string character;
		std::string text;         // directions and buttons
		std::vector<u32> ids;     // hits while the event is open
	};
	static std::optional<MoveEvent> s_ml_event;
	static u64 s_ml_last_press = 0;

	static constexpr u64 ML_LOOKBACK = 50;  // frames of directions before a press (236236 fits)
	static constexpr u64 ML_OPEN = 45;      // frames a press collects hits

	static std::string CharacterName(u32 id)
	{
		for (const Character& c : s_characters)
		{
			if (c.id == id)
				return c.name;
		}
		return fmt::format("character {}", id);
	}

	static void MoveLogWrite(const std::string& line)
	{
		const std::string path = Path::Combine(EmuFolders::Logs, "movelog.txt");
		if (std::FILE* fp = FileSystem::OpenCFile(path.c_str(), "ab"))
		{
			std::fwrite(line.data(), 1, line.size(), fp);
			std::fputc('\n', fp);
			std::fclose(fp);
		}
	}

	static void MoveLogClose()
	{
		if (!s_ml_event.has_value())
			return;
		std::string ids;
		for (const u32 id : s_ml_event->ids)
			ids += fmt::format("{}{}", ids.empty() ? "" : " ", id);
		MoveLogWrite(fmt::format("{:<12} | {:<44} | {}", s_ml_event->character, s_ml_event->text,
			ids.empty() ? std::string("no hit") : "id " + ids));
		s_ml_lines++;
		s_ml_event.reset();
	}

	static void MoveLogFrame()
	{
		u32 p1 = 0, p2 = 0;
		for (u32 i = 0; i < 10; i++)
		{
			const u32 f = memRead32(FIGHTER_SLOTS + i * 8);
			if (!f)
				continue;
			const u32 port = memRead32(f + 4);
			if (port == 0 && !p1)
				p1 = f;
			else if (port == 1 && !p2)
				p2 = f;
		}
		if (!p1 || !p2)
			return;

		const Rollback::PadInput in = Rollback::IsInputInjectionActive() ? Rollback::GetInput(0) : Rollback::CaptureLocalInput(0);
		RecFrame rf;
		rf.pressed = static_cast<u16>(~in.buttons);
		static constexpr int STICK = 64;
		if (in.lx < Pad::ANALOG_NEUTRAL_POSITION - STICK)
			rf.pressed |= 1u << 15;
		if (in.lx > Pad::ANALOG_NEUTRAL_POSITION + STICK)
			rf.pressed |= 1u << 13;
		if (in.ly < Pad::ANALOG_NEUTRAL_POSITION - STICK)
			rf.pressed |= 1u << 12;
		if (in.ly > Pad::ANALOG_NEUTRAL_POSITION + STICK)
			rf.pressed |= 1u << 14;
		rf.right = FacingRight(p1, p2, rf.pressed, std::fabs(ReadEEFloat(p1 + FIGHTER_X + 4)) > 0.02f);
		rf.air = std::fabs(ReadEEFloat(p1 + FIGHTER_X + 4)) > 0.02f;
		const u64 now = s_ml_frame++;
		s_ml_ring[now % s_ml_ring.size()] = rf;
		const u16 prev = (now > 0) ? s_ml_ring[(now - 1) % s_ml_ring.size()].pressed : rf.pressed;

		// Attack buttons of the local layout (A, B, C).
		static constexpr u8 bits[FucButtons::NUM_BUTTONS] = {7, 4, 5, 6, 2, 0, 3, 1}; // square .. R2
		static constexpr char letters[3] = {'A', 'B', 'C'};
		const FucButtons::Layout& layout = FucButtons::GetLocal();
		std::string pressed_now;
		for (u32 a = 0; a < 3; a++)
		{
			const u32 b = FucButtons::ButtonForAction(layout, a + 1);
			const u16 mask = (b < FucButtons::NUM_BUTTONS) ? static_cast<u16>(1u << bits[b]) : 0;
			if (mask && (rf.pressed & mask) && !(prev & mask))
				pressed_now += letters[a];
		}

		if (!pressed_now.empty())
		{
			// Buttons within 2 frames of the open press belong to it (L+M pressed together).
			if (s_ml_event.has_value() && now - s_ml_event->frame <= 2 && s_ml_event->ids.empty())
			{
				s_ml_event->text += "+" + pressed_now;
			}
			else
			{
				MoveLogClose();
				std::string dirs;
				const u64 first = std::max<u64>((now >= ML_LOOKBACK) ? now - ML_LOOKBACK : 0, s_ml_last_press);
				int last = -1, run = 0;
				for (u64 f = first; f <= now; f++)
				{
					const int d = Numpad(s_ml_ring[f % s_ml_ring.size()]);
					if (d == last)
					{
						run++;
						continue;
					}
					if (last >= 0)
						dirs += fmt::format("{}({}) ", last, run);
					last = d;
					run = 1;
				}
				dirs += fmt::format("{}({})", last, run);
				MoveEvent ev;
				ev.frame = now;
				ev.character = CharacterName(memRead32(p1 + 0xc));
				ev.text = fmt::format("{}{} > {}", rf.air ? "air: " : "", dirs, pressed_now);
				s_ml_event = std::move(ev);
				s_ml_last_press = now + 1;
			}
		}

		// New hit history entries (newest first; the game clears the history when a combo ends).
		u32 hist[MAX_STEPS];
		u32 count = 0;
		for (u32 i = 0; i < MAX_STEPS; i++)
		{
			hist[i] = memRead32(p1 + FIGHTER_HISTORY + i * 4);
			if (count == i && static_cast<s32>(hist[i]) >= 0)
				count++;
		}
		const u32 known = (count >= s_move_log_count) ? s_move_log_count : 0;
		for (int j = static_cast<int>(count - known) - 1; j >= 0; j--)
		{
			Console.WriteLn(fmt::format("Challenge: hit {}", hist[j]));
			if (s_ml_event.has_value())
				s_ml_event->ids.push_back(hist[j]);
			else
				MoveLogWrite(fmt::format("{:<12} | {:<44} | id {}", CharacterName(memRead32(p1 + 0xc)), "(hit without a new press)", hist[j]));
		}
		s_move_log_count = count;

		if (s_ml_event.has_value() && now - s_ml_event->frame >= ML_OPEN)
			MoveLogClose();
	}

	/// Starts or stops the move log when the switch changed. CPU thread.
	static void MoveLogUpdate()
	{
		const bool on = s_move_log.load();
		if (on == s_move_log_running)
		{
			if (on)
				MoveLogFrame();
			return;
		}
		s_move_log_running = on;
		if (on)
		{
			s_move_log_count = 0;
			s_right_sign = 0.0f;
			s_ml_frame = 0;
			s_ml_lines = 0;
			s_ml_last_press = 0;
			s_ml_event.reset();
			const std::time_t t = std::time(nullptr);
			std::tm tm = {};
#ifdef _WIN32
			localtime_s(&tm, &t);
#else
			localtime_r(&t, &tm);
#endif
			char stamp[32];
			std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
			MoveLogWrite(fmt::format("=== Move log started {} (directions relative to facing: 6 = forward; "
			                         "digit(frames) ... > buttons)", stamp));
			Host::AddIconOSDMessage("MoveLog", ICON_FA_CIRCLE, "Move log ON: every attack goes to logs\\movelog.txt (F7 = off)", 5.0f);
		}
		else
		{
			MoveLogClose();
			MoveLogWrite(fmt::format("=== Move log stopped, {} moves", s_ml_lines));
			Host::AddIconOSDMessage("MoveLog", ICON_FA_CHECK, fmt::format("Move log OFF: {} moves written", s_ml_lines), 5.0f);
		}
	}
} // namespace Challenges

void Challenges::SetMoveLog(bool on)
{
	s_move_log = on;
}

void Challenges::ToggleMoveLog()
{
	s_move_log = !s_move_log.load();
}

void Challenges::OnScriptedFrame()
{
	MoveLogUpdate();
	if (s_move_log_running)
		return;
	bool recording;
	{
		std::unique_lock lock(s_mutex);
		recording = s_recording && !s_mode;
	}
	if (memRead32(GAME_MODE) == 8 && memRead32(SCENE) == 12)
	{
		FillGauge();
		TrackCombo();
		if (recording)
			RecordFrame();
		CheckClear();
		if (!recording)
			CaptureFrame(); // tests: a scripted clear saves a demo
	}
}

namespace Challenges
{
	// ---- YAML writing (the schema LoadFolder reads, flat form) ----

	static std::string Quote(std::string_view text)
	{
		std::string out = "\"";
		for (const char c : text)
		{
			if (c == '"' || c == '\\')
				out += '\\';
			if (c == '\n' || c == '\r')
				out += ' ';
			else
				out += c;
		}
		return out + "\"";
	}

	static bool WriteChallengeFile(const std::string& file, const std::vector<Challenge>& list, Error* error)
	{
		std::string text = "# Mawarunco challenges (written by the challenge editor).\nversion: 1\nchallenges:\n";
		for (const Challenge& c : list)
		{
			text += fmt::format("  - character: {}\n    name: {}\n", Quote(c.character), Quote(c.name));
			if (!c.description.empty())
				text += fmt::format("    description: {}\n", Quote(c.description));
			if (c.difficulty > 0)
				text += fmt::format("    difficulty: {}\n", c.difficulty);
			text += "    steps:\n";
			for (const Step& st : c.steps)
				text += fmt::format("      - input: {}\n        id: {}\n", Quote(st.input), st.id);
		}
		const std::string folder = Folder();
		FileSystem::EnsureDirectoryExists(folder.c_str(), false);
		const std::string path = Path::Combine(folder, file);
		const std::string temp = path + ".tmp";
		if (!FileSystem::WriteStringToFile(temp.c_str(), text) || !FileSystem::RenamePath(temp.c_str(), path.c_str(), error))
		{
			if (error && !error->IsValid())
				Error::SetString(error, fmt::format("cannot write {}", file));
			return false;
		}
		return true;
	}

	/// The challenges of one file, or nothing if the file has problems (it is not rewritten then).
	static std::optional<std::vector<Challenge>> ChallengesOfFile(const std::string& file, Error* error)
	{
		std::vector<std::string> problems;
		std::vector<Challenge> all = LoadFolder(Folder(), &problems);
		for (const std::string& p : problems)
		{
			if (p.starts_with(file + ":"))
			{
				Error::SetString(error, fmt::format("{} has a problem, fix it first: {}", file, p));
				return std::nullopt;
			}
		}
		std::erase_if(all, [&](const Challenge& c) { return c.file != file; });
		return all;
	}

	// ---- Demos ----

	struct Demo
	{
		std::string character;
		std::vector<u32> ids;
		std::vector<u16> frames;
	};

	/// Buttons per frame as "ffff*30 dfff*2 ..." (hex, active low, run length).
	static std::string EncodeFrames(const std::vector<u16>& frames)
	{
		std::string out;
		for (size_t i = 0; i < frames.size();)
		{
			size_t n = 1;
			while (i + n < frames.size() && frames[i + n] == frames[i])
				n++;
			out += fmt::format("{}{:04x}{}", out.empty() ? "" : " ", frames[i], (n > 1) ? fmt::format("*{}", n) : std::string());
			i += n;
		}
		return out;
	}

	static std::vector<u16> DecodeFrames(std::string_view text)
	{
		std::vector<u16> out;
		for (const std::string_view token : StringUtil::SplitString(text, ' ', true))
		{
			const size_t star = token.find('*');
			const std::optional<u32> value = StringUtil::FromChars<u32>(token.substr(0, star), 16);
			const std::optional<u32> count = (star == std::string_view::npos) ? std::optional<u32>(1) :
			                                                                    StringUtil::FromChars<u32>(token.substr(star + 1));
			if (!value || !count || *value > 0xffff || *count == 0 || out.size() + *count > MAX_DEMO_FRAMES)
				return {};
			out.insert(out.end(), *count, static_cast<u16>(*value));
		}
		return out;
	}

	static std::vector<Demo> LoadDemos()
	{
		std::vector<Demo> demos;
		const std::string path = Path::Combine(Folder(), "demos.yaml");
		const std::optional<std::string> text = FileSystem::ReadFileToString(path.c_str());
		if (!text.has_value())
			return demos;
		Error error;
		std::optional<ryml::Tree> tree = ParseYAMLFromString(ryml::to_csubstr(*text), "demos.yaml", &error);
		if (!tree.has_value())
			return demos;
		const ryml::ConstNodeRef root = tree->crootref();
		if (!root.is_map() || !root.has_child("demos") || !root["demos"].is_seq())
			return demos;
		for (const ryml::ConstNodeRef d : root["demos"].children())
		{
			auto field = [&](const char* key) {
				if (!d.is_map() || !d.has_child(ryml::to_csubstr(key)) || !d[ryml::to_csubstr(key)].has_val())
					return std::string();
				const ryml::csubstr v = d[ryml::to_csubstr(key)].val();
				return std::string(v.str, v.len);
			};
			Demo demo;
			demo.character = field("character");
			for (const std::string_view id : StringUtil::SplitString(field("ids"), ' ', true))
				demo.ids.push_back(StringUtil::FromChars<u32>(id).value_or(0));
			demo.frames = DecodeFrames(field("frames"));
			if (!demo.character.empty() && !demo.ids.empty() && !demo.frames.empty())
				demos.push_back(std::move(demo));
		}
		return demos;
	}

	static std::vector<u32> IdsOf(const Challenge& c)
	{
		std::vector<u32> ids;
		for (const Step& st : c.steps)
		{
			if (st.id != NEVER_MATCHES && st.id != 0)
				ids.push_back(st.id);
		}
		return ids;
	}

	static bool SaveDemo(const Demo& demo)
	{
		std::vector<Demo> demos = LoadDemos();
		bool replaced = false;
		for (Demo& d : demos)
		{
			if (d.character == demo.character && d.ids == demo.ids)
			{
				if (d.frames.size() <= demo.frames.size())
					return false; // the saved one is as short or shorter
				d = demo;
				replaced = true;
			}
		}
		if (!replaced)
			demos.push_back(demo);
		std::string text = "# Demos of Mawarunco challenges: the inputs of a clear from the start of the fight.\n"
		                   "# Written by Mawarunco when a challenge is cleared; delete an entry to record it again.\nversion: 1\ndemos:\n";
		for (const Demo& d : demos)
		{
			std::string ids;
			for (const u32 id : d.ids)
				ids += fmt::format("{}{}", ids.empty() ? "" : " ", id);
			text += fmt::format("  - character: {}\n    ids: {}\n    frames: {}\n", Quote(d.character), Quote(ids),
				Quote(EncodeFrames(d.frames)));
		}
		const std::string folder = Folder();
		FileSystem::EnsureDirectoryExists(folder.c_str(), false);
		return FileSystem::WriteStringToFile(Path::Combine(folder, "demos.yaml").c_str(), text);
	}

	/// Loads the demo of the chosen challenge for playback (CPU thread). False if there is none.
	static bool LoadDemoFrames(const Challenge& c)
	{
		const std::vector<u32> ids = IdsOf(c);
		for (Demo& d : LoadDemos())
		{
			if (d.character == c.character && d.ids == ids)
			{
				s_demo_frames = std::move(d.frames);
				s_demo_pos = 0;
				s_demo_best = 0;
				s_demo_started = false;
				return true;
			}
		}
		Host::AddIconOSDMessage("ChallengeDemo", ICON_FA_TRIANGLE_EXCLAMATION,
			"No demo for this challenge yet: clear it once to record one.", 6.0f);
		return false;
	}

	static void StopDemo(const char* message)
	{
		{
			std::unique_lock lock(s_mutex);
			s_demo_running = false;
		}
		// The rest of this fight is the player's, but not from its start: no demo from it.
		s_cap_active = false;
		s_cap_done = true;
		if (s_injecting)
		{
			Rollback::EndInputInjection();
			s_injecting = false;
		}
		Host::AddIconOSDMessage("ChallengeDemo", ICON_FA_CHECK, message, 4.0f);
		Console.WriteLn(fmt::format("Challenge: {} (progress {}, {} of {} frames)", message, s_demo_best,
			std::min(s_demo_pos, s_demo_frames.size()), s_demo_frames.size()));
	}

	/// One frame of a demo in the mission: closes the intro text, then plays the recorded buttons.
	static void DemoFrame()
	{
		if (!s_injecting)
		{
			Error error;
			if (!Rollback::BeginInputInjection(&error, false))
			{
				StopDemo("Demo: cannot take over the input.");
				return;
			}
			s_injecting = true;
		}
		// START on the controller stops the demo (the player gets the controller back).
		if (!(Rollback::CaptureLocalInput(0).buttons & (1u << 11)))
		{
			StopDemo("Demo stopped.");
			return;
		}
		Rollback::PadInput in{};
		// The demo starts with the mission's intro text, like its recording (it closes the text itself, at the
		// same frame: the fight then starts from exactly the same state).
		if (!s_demo_started)
		{
			if (IntroReady(memRead32(GAME_FLAGS)))
			{
				s_demo_started = true;
				s_demo_pos = 0;
			}
		}
		if (s_demo_started)
		{
			s_demo_best = std::max(s_demo_best, s_progress.load(std::memory_order_relaxed));
			if (s_demo_pos >= s_demo_frames.size() + DEMO_TAIL)
			{
				StopDemo("Demo finished. Your turn.");
				return;
			}
			if (s_demo_pos < s_demo_frames.size())
				in.buttons = s_demo_frames[s_demo_pos];
			s_demo_pos++;
		}
		Rollback::SetInput(0, in);
		Rollback::SetInput(1, Rollback::PadInput{});
	}

	/// Keeps the player's buttons from the start of the fight; at the clear they become the challenge's demo.
	static void CaptureFrame()
	{
		Challenge ch;
		{
			std::unique_lock lock(s_mutex);
			if (!s_pending_set || !s_installed || s_demo_running)
				return;
			ch = s_pending;
		}
		if (memRead32(COND0_CHECK) != COMBINATION_CHECK)
			return;
		// An attempt starts when the mission's intro text appears (also after a retry): the time until the player
		// closes it changes the state the fight starts from, so it is part of the demo.
		const u32 flags = memRead32(GAME_FLAGS);
		const bool intro = IntroReady(flags);
		const bool fighting = (flags & 0x10) != 0;
		const bool done = (memRead32(COND0) & 1) != 0;
		if (intro && !s_cap_prev_intro)
		{
			s_cap_active = true;
			s_cap_done = false;
			s_cap.clear();
		}
		s_cap_prev_intro = intro;
		if (!s_cap_active)
			return;
		if (!intro && !fighting && !done)
		{
			s_cap_active = false; // left the mission
			return;
		}
		if (done)
		{
			s_cap_active = false;
			s_cap_done = true;
			Demo demo;
			demo.character = ch.character;
			demo.ids = IdsOf(ch);
			demo.frames = s_cap;
			if (!demo.frames.empty() && SaveDemo(demo))
			{
				Console.WriteLn(fmt::format("Challenge: demo saved ({} frames)", demo.frames.size()));
				Host::AddIconOSDMessage("ChallengeDemo", ICON_FA_FLOPPY_DISK, "Challenge demo saved.", 4.0f);
			}
			return;
		}
		const Rollback::PadInput in = Rollback::IsInputInjectionActive() ? Rollback::GetInput(0) : Rollback::CaptureLocalInput(0);
		u16 pressed = static_cast<u16>(~in.buttons);
		static constexpr int STICK = 64;
		if (in.lx < Pad::ANALOG_NEUTRAL_POSITION - STICK)
			pressed |= 1u << 15;
		if (in.lx > Pad::ANALOG_NEUTRAL_POSITION + STICK)
			pressed |= 1u << 13;
		if (in.ly < Pad::ANALOG_NEUTRAL_POSITION - STICK)
			pressed |= 1u << 12;
		if (in.ly > Pad::ANALOG_NEUTRAL_POSITION + STICK)
			pressed |= 1u << 14;
		s_cap.push_back(static_cast<u16>(~pressed));
		if (s_cap.size() >= MAX_DEMO_FRAMES)
		{
			s_cap_active = false;
			s_cap_done = true; // too long for a demo
		}
	}
} // namespace Challenges

bool Challenges::IsFollowUp(const std::vector<MoveEntry>& moves, u32 id, std::string_view input)
{
	return std::any_of(moves.begin(), moves.end(), [id, input](const MoveEntry& m) {
		return m.id == id && m.input == input && !m.after.empty();
	});
}

void Challenges::MarkFollowUps(std::vector<Challenge>& challenges)
{
	std::string character;
	std::vector<MoveEntry> moves;
	for (Challenge& c : challenges)
	{
		if (c.character != character)
		{
			character = c.character;
			moves = LoadMoves(character);
		}
		for (Step& st : c.steps)
			st.follow_up = IsFollowUp(moves, st.id, st.input);
	}
}

std::vector<Challenges::MoveEntry> Challenges::LoadMoves(const std::string& character)
{
	std::vector<MoveEntry> moves;
	const std::string path = Path::Combine(Folder(), "moves.yaml");
	const std::optional<std::string> text = FileSystem::ReadFileToString(path.c_str());
	if (!text.has_value())
		return moves;
	Error error;
	std::optional<ryml::Tree> tree = ParseYAMLFromString(ryml::to_csubstr(*text), "moves.yaml", &error);
	if (!tree.has_value())
		return moves;
	const ryml::ConstNodeRef root = tree->crootref();
	if (!root.is_map() || !root.has_child("characters") || !root["characters"].is_map())
		return moves;
	for (const ryml::ConstNodeRef chr : root["characters"].children())
	{
		if (FindCharacter(std::string_view(chr.key().str, chr.key().len)) != character || !chr.is_seq())
			continue;
		for (const ryml::ConstNodeRef m : chr.children())
		{
			auto field = [&](const char* key) {
				if (!m.is_map() || !m.has_child(ryml::to_csubstr(key)) || !m[ryml::to_csubstr(key)].has_val())
					return std::string();
				const ryml::csubstr v = m[ryml::to_csubstr(key)].val();
				return std::string(v.str, v.len);
			};
			MoveEntry e;
			e.id = StringUtil::FromChars<u32>(field("id")).value_or(0);
			e.input = field("input");
			e.note = field("note");
			e.name = field("name");
			e.unsure = (field("status") == "unsure");
			if (m.is_map() && m.has_child("after"))
			{
				const ryml::ConstNodeRef after = m["after"];
				auto add_after = [&e](ryml::csubstr v) {
					if (const std::optional<u32> id = StringUtil::FromChars<u32>(std::string_view(v.str, v.len)); id.has_value())
						e.after.push_back(*id);
				};
				if (after.is_seq())
				{
					for (const ryml::ConstNodeRef a : after.children())
					{
						if (a.has_val())
							add_after(a.val());
					}
				}
				else if (after.has_val())
				{
					add_after(after.val());
				}
			}
			Notation n;
			if (e.id > 0 && e.id < 0xffff && ParseInput(e.input, &n))
				moves.push_back(std::move(e));
		}
	}
	return moves;
}

std::string Challenges::SaveChallenge(const Challenge& c, const std::string& original_file, const std::string& original_name,
	Error* error)
{
	if (c.name.empty() || FindCharacter(c.character).empty())
	{
		Error::SetString(error, "a challenge needs a name and a character");
		return {};
	}
	if (const size_t checked = CheckedSteps(c); checked == 0 || checked > MAX_CHALLENGE_STEPS)
	{
		Error::SetString(error, fmt::format("a challenge has 1 to {} moves (plus jc, djc, sj, ff, tkc, r, abc)", MAX_CHALLENGE_STEPS));
		return {};
	}
	for (const Step& st : c.steps)
	{
		Notation n;
		if (!ParseInput(st.input, &n) || (n.marker.empty() && (st.id == 0 || st.id >= NEVER_MATCHES)))
		{
			Error::SetString(error, fmt::format("step '{}' needs numpad notation and a move ID", st.input));
			return {};
		}
	}
	// Built-in challenges come back with every update: an edited one is a copy in custom.yaml.
	const bool in_place = !original_file.empty() && original_file != "default.yaml";
	const std::string target = in_place ? original_file : std::string("custom.yaml");
	std::optional<std::vector<Challenge>> list = ChallengesOfFile(target, error);
	if (!list.has_value())
		return {};
	const std::string old_name = in_place && !original_name.empty() ? original_name : c.name;
	Challenge saved = c;
	saved.file = target;
	bool replaced = false;
	for (Challenge& existing : *list)
	{
		if (existing.character == c.character && existing.name == old_name)
		{
			existing = saved;
			replaced = true;
			break;
		}
	}
	if (!replaced)
		list->push_back(saved);
	if (!WriteChallengeFile(target, *list, error))
		return {};
	return target;
}

bool Challenges::DeleteChallenge(const std::string& file, const std::string& character, const std::string& name, Error* error)
{
	if (file.empty() || file == "default.yaml")
	{
		Error::SetString(error, "built-in challenges cannot be deleted (updates bring them back)");
		return false;
	}
	std::optional<std::vector<Challenge>> list = ChallengesOfFile(file, error);
	if (!list.has_value())
		return false;
	const size_t before = list->size();
	std::erase_if(*list, [&](const Challenge& c) { return c.character == character && c.name == name; });
	if (list->size() == before)
	{
		Error::SetString(error, "the challenge is not in its file any more");
		return false;
	}
	return WriteChallengeFile(file, *list, error);
}

bool Challenges::HasDemo(const Challenge& c)
{
	const std::vector<u32> ids = IdsOf(c);
	for (const Demo& d : LoadDemos())
	{
		if (d.character == c.character && d.ids == ids)
			return true;
	}
	return false;
}

void Challenges::SetButtonTest(bool on)
{
	s_button_test.store(on, std::memory_order_relaxed);
}

void Challenges::SetDemo(bool on)
{
	std::unique_lock lock(s_mutex);
	s_demo_request = on;
	s_demo_auto = on;
}

bool Challenges::OwnsInput()
{
	return s_injecting;
}

void Challenges::OnInputPolled()
{
	MoveLogUpdate();
	bool mode;
	{
		std::unique_lock lock(s_mutex);
		mode = s_mode;
	}
	const bool on_select = mode && memRead32(GAME_MODE) == 8 && memRead32(SCENE) == 14;
	if (!on_select && s_sequence < 0)
	{
		bool recording, demo;
		{
			std::unique_lock lock(s_mutex);
			s_on_select = false;
			recording = s_recording;
			demo = s_demo_running;
		}
		if (demo && mode)
		{
			if (memRead32(GAME_MODE) == 8 && memRead32(SCENE) == 12)
			{
				FillGauge();
				DemoFrame();
				return;
			}
			// Between the screens (loading): nothing to play yet, the input is the player's.
			if (s_injecting)
			{
				Rollback::EndInputInjection();
				s_injecting = false;
			}
			return;
		}
		if (s_injecting)
		{
			Rollback::EndInputInjection();
			s_injecting = false;
		}
		if (memRead32(GAME_MODE) == 8 && memRead32(SCENE) == 12)
		{
			FillGauge();
			// Run-ahead: a speculative frame is undone by the restore. The combo, the clear, the recording and
			// the demo capture follow the real frames only (a predicted move that starts a frame later in the
			// real frame looked like a shrinking history = a new combo, and long combos lost their start).
			if (RunAhead::IsSpeculative())
				return;
			TrackCombo();
			if (recording)
				RecordFrame();
			CheckClear();
			if (!recording)
				CaptureFrame();
		}
		return;
	}
	if (s_reload)
	{
		// Back from recording: the new challenges appear in the list.
		s_reload = false;
		std::vector<Challenge> all = LoadFolder(Folder(), nullptr);
		std::unique_lock lock(s_mutex);
		s_all = std::move(all);
		s_list_character = 0;
		s_recording = false;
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
	{
		// The portrait of this character, if the player has none yet: once the screen has settled.
		static u32 s_portrait_chr = 0xffffffffu;
		static u32 s_portrait_frames = 0;
		s_portrait_frames = (chr_id == s_portrait_chr) ? s_portrait_frames + 1 : 0;
		s_portrait_chr = chr_id;
		if (s_portrait_frames == 90)
		{
			for (const Character& c : s_characters)
			{
				if (c.id == chr_id && !FileSystem::FileExists(ShippedPortraitFile(c.name).c_str()) &&
					!FileSystem::FileExists(PortraitFile(c.name).c_str()))
					SavePortrait();
			}
		}
	}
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
		if (s_demo_running && s_demo_started)
			s_demo_running = false; // back from the demo's mission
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
			if (!name.empty())
				s_list.push_back(RECORD_ENTRY);
			if (s_demo_auto && !s_start_name.empty() && name == s_start_character)
			{
				s_demo_auto = false;
				start = true; // the demo's challenge starts by itself (the cursor is on it)
			}
			s_start_name.clear();
			s_rec_character = name;
		}
		const size_t n = s_list.size();
		if (n > 0)
		{
			if (up)
				s_cursor = (s_cursor + n - 1) % n;
			if (down)
				s_cursor = (s_cursor + 1) % n;
			if (start && s_list[s_cursor] == RECORD_ENTRY)
			{
				// Recording: the combo mission with a step that never matches (it never ends by success).
				Challenge rec;
				rec.character = s_rec_character;
				rec.name = "Recording";
				rec.steps.push_back(Step{"5B", NEVER_MATCHES});
				chosen = std::move(rec);
				s_recording = true;
				s_rec_live.clear();
			}
			else if (start)
			{
				chosen = s_all[s_list[s_cursor]];
				s_recording = false;
				if (std::exchange(s_demo_request, false))
				{
					// Demo: a step that never matches at the end, so the game cannot count it as cleared.
					chosen->steps.push_back(Step{"5B", NEVER_MATCHES});
					s_demo_running = true;
				}
			}
		}
	}
	if (chosen.has_value())
	{
		bool demo;
		{
			std::unique_lock lock(s_mutex);
			demo = s_demo_running;
		}
		if (demo && !LoadDemoFrames(*chosen))
		{
			std::unique_lock lock(s_mutex);
			s_demo_running = false;
		}
		if (s_recording)
			s_rec_moves = LoadMoves(chosen->character);
		s_cap_active = s_cap_done = false;
		SetPending(*chosen);
		if (Install())
			s_sequence = 0;
		s_rec_frame = s_rec_used = 0;
		s_rec_seen.clear();
		s_right_sign = 0.0f;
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
		{
			if (st.id != 0) // the extra notation is not checked
				ids.push_back(st.id);
		}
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
	// The game gets one step that never matches, so it never clears the mission itself and the combo can be
	// longer than its 24 condition steps; Mawarunco follows the combo and clears it (TrackCombo, CheckClear).
	for (size_t i = 0; i < MAX_STEPS; i++)
		memWrite32(STEPS + static_cast<u32>(i) * 4, (i == 0) ? NEVER_MATCHES : 0);
	const size_t installed_steps = ids.size();
	s_check_ids = std::move(ids);
	ResetTracking();
	memWrite32(FLAG, 1);
	memWrite32(SETTER, SETTER_PATCH[0]);
	memWrite32(SETTER + 4, SETTER_PATCH[1]);
	{
		std::unique_lock lock(s_mutex);
		s_installed = true;
	}
	Console.WriteLn(fmt::format("Challenge: installed ({} steps).", installed_steps));
	return true;
}

void Challenges::OnShutdown()
{
	s_move_log = false;
	MoveLogUpdate(); // closes the log
	ClearPending();
	ClearMode();
	if (s_injecting)
	{
		Rollback::EndInputInjection();
		s_injecting = false;
	}
	s_sequence = -1;
	s_reload = false;
	s_rec_frame = s_rec_used = 0;
	s_rec_seen.clear();
	s_check_ids.clear();
	ResetTracking();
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
	/// Width of one step on the bar (with the separator in front of it unless it is the first).
	static float StepWidth(const Notation& n, float cell, bool separator)
	{
		const float gap = cell * 0.12f;
		float w = separator ? cell * 0.45f : 0.0f;
		if (!n.marker.empty())
			return w + cell * (0.3f + 0.42f * static_cast<float>(n.marker.size())) + gap;
		if (n.jump)
			w += cell * 0.7f + gap;
		w += static_cast<float>(n.directions.size()) * (cell * 0.82f + gap);
		return w + static_cast<float>(n.buttons.size()) * (cell + gap);
	}

	/// Rows the combo needs between x and max_x (it wraps before a step that does not fit).
	static int ComboRows(const std::vector<Step>& steps, float x, float max_x, float cell)
	{
		int rows = 1;
		float cur = x;
		bool first = true;
		for (const Step& st : steps)
		{
			Notation n;
			if (!ParseInput(st.input, &n))
				continue;
			const float sw = StepWidth(n, cell, !first);
			if (!first && cur + sw > max_x)
			{
				rows++;
				cur = x;
			}
			cur += sw;
			first = false;
		}
		return rows;
	}

	/// A long combo shows at most this many rows of the bar at a time.
	static constexpr int MAX_BAR_ROWS = 3;

	/// The steps of a long combo that fit in MAX_BAR_ROWS rows: whole rows, scrolled so that the next move to do
	/// (index "progress" among the moves) is in view with the row before it. Returns [first, last).
	static std::pair<size_t, size_t> VisibleSteps(const std::vector<Step>& steps, float x, float max_x, float cell, u32 progress)
	{
		std::vector<int> row(steps.size(), 0);
		int r = 0;
		float cur = x;
		bool first = true;
		size_t target = steps.size();
		u32 moves = 0;
		for (size_t i = 0; i < steps.size(); i++)
		{
			Notation n;
			if (ParseInput(steps[i].input, &n))
			{
				const float sw = StepWidth(n, cell, !first);
				if (!first && cur + sw > max_x)
				{
					r++;
					cur = x;
				}
				cur += sw;
				first = false;
				if (n.marker.empty())
				{
					if (moves == progress && target == steps.size())
						target = i;
					moves++;
				}
			}
			row[i] = r;
		}
		const int total = r + 1;
		if (total <= MAX_BAR_ROWS)
			return {0, steps.size()};
		const int target_row = (target < steps.size()) ? row[target] : r;
		const int first_row = std::clamp(target_row - 1, 0, total - MAX_BAR_ROWS);
		size_t a = 0;
		while (a < steps.size() && row[a] < first_row)
			a++;
		size_t b = a;
		while (b < steps.size() && row[b] < first_row + MAX_BAR_ROWS)
			b++;
		return {a, b};
	}

	/// The visible part of a combo and the progress within it (see VisibleSteps).
	static std::vector<Step> WindowSteps(const std::vector<Step>& steps, float x, float max_x, float cell, u32* progress)
	{
		const auto [a, b] = VisibleSteps(steps, x, max_x, cell, *progress);
		const u32 before = static_cast<u32>(std::count_if(steps.begin(), steps.begin() + a, [](const Step& st) { return st.id != 0; }));
		*progress = (*progress > before) ? *progress - before : 0;
		return std::vector<Step>(steps.begin() + a, steps.begin() + b);
	}

	/// Draws the combo from x on the row centred at cy; a step that would pass max_x starts the next row
	/// (row_h lower). Returns the x where the last row ends.
	static float DrawCombo(ImDrawList* dl, float x, float cy, float cell, const std::vector<Step>& steps, u32 progress, bool all_dim,
		float max_x = FLT_MAX, float row_h = 0.0f)
	{
		static constexpr ImU32 tile = IM_COL32(110, 110, 118, 255);
		static constexpr ImU32 arrow = IM_COL32(190, 150, 255, 255);
		const float gap = cell * 0.12f;
		const float x_start = x;
		u32 checked = 0; // moves before this step
		for (size_t i = 0; i < steps.size(); i++)
		{
			Notation n;
			if (!ParseInput(steps[i].input, &n))
				continue;
			// A move is dimmed once it is done; the extra notation once the move after it is done. Both: the move with
			// index "checked" has landed. (A note at the very end dims with all_dim, when the challenge is cleared.)
			const bool dim = all_dim || checked < progress;
			if (n.marker.empty())
				checked++;
			if (i > 0 && row_h > 0.0f && x + StepWidth(n, cell, true) > max_x)
			{
				x = x_start;
				cy += row_h;
			}
			if (i > 0 && steps[i].follow_up)
			{
				// A follow-up: "~" instead of the arrow (236A~236A).
				ImFont* font = ImGui::GetFont();
				const float fs = cell * 0.7f;
				const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, "~");
				dl->AddText(font, fs, ImVec2(x + (cell * 0.4f - ts.x) * 0.5f, cy - ts.y * 0.5f), Dim(IM_COL32(184, 208, 74, 255), dim), "~");
				x += cell * 0.45f;
			}
			else if (i > 0)
			{
				const float s = cell * 0.30f, cx = x + cell * 0.18f;
				dl->AddTriangleFilled(ImVec2(cx - s * 0.5f, cy - s), ImVec2(cx + s * 0.5f, cy), ImVec2(cx - s * 0.5f, cy + s), Dim(tile, dim));
				x += cell * 0.45f;
			}
			if (!n.marker.empty())
			{
				// Extra notation: a plate with its letters (JC, DJC, SJ, FF).
				const float pw = cell * (0.3f + 0.42f * static_cast<float>(n.marker.size()));
				dl->AddRectFilled(ImVec2(x, cy - cell * 0.36f), ImVec2(x + pw, cy + cell * 0.36f), Dim(IM_COL32(70, 40, 90, 255), dim),
					cell * 0.18f);
				dl->AddRect(ImVec2(x, cy - cell * 0.36f), ImVec2(x + pw, cy + cell * 0.36f), Dim(IM_COL32(200, 160, 255, 255), dim),
					cell * 0.18f, cell * 0.05f);
				ImFont* font = ImGui::GetFont();
				const float fs = cell * 0.5f;
				const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, n.marker.c_str());
				dl->AddText(font, fs, ImVec2(x + (pw - ts.x) * 0.5f, cy - ts.y * 0.5f), Dim(IM_COL32(240, 225, 255, 255), dim),
					n.marker.c_str());
				x += pw + gap;
				continue;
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
			// Buttons: a coloured disc with A / B / C (weak / medium / strong) each; two discs for a throw (6AB).
			for (const char b : n.buttons)
			{
				const ImU32 disc = (b == 'A') ? IM_COL32(230, 190, 40, 255) :
				                   (b == 'B') ? IM_COL32(40, 170, 70, 255) : IM_COL32(50, 110, 230, 255);
				const ImVec2 c(x + cell * 0.5f, cy);
				dl->AddCircleFilled(c, cell * 0.5f, Dim(disc, dim));
				dl->AddCircle(c, cell * 0.5f, Dim(IM_COL32(255, 255, 255, 200), dim), 0, cell * 0.06f);
				const char label[2] = {b, 0};
				ImFont* font = ImGui::GetFont();
				const float fs = cell * 0.68f;
				const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, label);
				dl->AddText(font, fs, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), Dim(IM_COL32(255, 255, 255, 255), dim), label);
				x += cell + gap;
			}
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
			{
				if (i == RECORD_ENTRY)
				{
					Challenge rec;
					rec.character = s_rec_character;
					rec.name = "+ Record a new challenge";
					rec.description = "Play combos against the dummy. Every combo of 2 or more hits is saved to "
					                  "challenges/recorded.yaml. Leave the mission from the pause menu to come back here.";
					list.push_back(std::move(rec));
				}
				else
				{
					list.push_back(s_all[i]);
				}
			}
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
			// The last entry is "Record a new challenge".
			const std::string header = (cursor + 1 >= n) ? std::string("RECORD") :
				fmt::format("CHALLENGE {} / {}", cursor + 1, n - 1);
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
			for (size_t line_start = 0; desc.size() - line_start > 70;)
			{
				size_t cut = desc.rfind(' ', line_start + 70);
				if (cut == std::string::npos || cut <= line_start)
					cut = line_start + 70;
				desc[cut] = '\n';
				line_start = cut + 1;
			}
			text(56, 426, 17, cream, desc);
			// The combo between the description and the controls line: smaller for a long combo, and cut with
			// "+N" when even the smallest size does not fit.
			const float lines = static_cast<float>(1 + std::count(desc.begin(), desc.end(), '\n'));
			const float top = Y(426.0f + 21.0f * lines + 4.0f);
			const float room = Y(534.0f) - top;
			const float left = X(56), right = X(628);
			float cell = h * (30.0f / 620.0f);
			const float min_cell = h * (15.0f / 620.0f);
			auto height = [&](const std::vector<Step>& st, float cl, float max_x) {
				return static_cast<float>(ComboRows(st, left, max_x, cl)) * cl * 1.15f;
			};
			while (cell > min_cell && height(c.steps, cell, right) > room)
				cell = std::max(min_cell, cell * 0.92f);
			std::vector<Step> shown = c.steps;
			float max_x = right;
			if (height(shown, cell, right) > room)
			{
				// Room for "+N" at the end of the last row.
				max_x = right - cell * 2.6f;
				const int max_rows = std::max(1, static_cast<int>(room / (cell * 1.15f)));
				while (shown.size() > 1 && ComboRows(shown, left, max_x, cell) > max_rows)
					shown.pop_back();
			}
			DrawCombo(dl, left, top + cell * 0.575f, cell, shown, 0, false, max_x, cell * 1.15f);
			if (shown.size() < c.steps.size())
			{
				const std::string more = fmt::format("+{}", c.steps.size() - shown.size());
				const float fs = cell * 0.85f;
				const int rows = ComboRows(shown, left, max_x, cell);
				const float cy = top + cell * 0.575f + static_cast<float>(rows - 1) * cell * 1.15f;
				const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, more.c_str());
				dl->AddText(font, fs, ImVec2(right - ts.x, cy - ts.y * 0.5f), gold, more.c_str());
			}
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

	bool recording;
	std::vector<Step> live;
	std::string message;
	{
		std::unique_lock lock(s_mutex);
		recording = s_recording;
		live = s_rec_live;
		if (std::chrono::steady_clock::now() - s_rec_message_time < std::chrono::seconds(4))
			message = s_rec_message;
	}
	if (recording)
	{
		if (ReadEE32(GAME_MODE) != 8 || ReadEE32(SCENE) != 12 || !(ReadEE32(GAME_FLAGS) & 0x10))
			return;
		const float top = y0 + h * (31.0f / 620.0f);
		const float bh = h * (27.0f / 620.0f);
		const float cy = top + bh * 0.5f;
		ImDrawList* dl = ImGui::GetBackgroundDrawList();
		ImFont* font = ImGui::GetFont();
		const float fs = bh * 0.55f;
		const float msg_w = message.empty() ? 0.0f : font->CalcTextSizeA(fs, FLT_MAX, 0.0f, message.c_str()).x + bh * 0.8f;
		const float cx0 = x0 + bh * 2.6f, cmax = std::max(x1 - msg_w - bh * 0.3f, x0 + (x1 - x0) * 0.5f);
		// A long recording shows its newest rows.
		u32 rec_progress = static_cast<u32>(std::count_if(live.begin(), live.end(), [](const Step& st) { return st.id != 0; }));
		const std::vector<Step> shown = WindowSteps(live, cx0, cmax, bh * 0.86f, &rec_progress);
		const int rows = ComboRows(shown, cx0, cmax, bh * 0.86f);
		dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, top + bh * static_cast<float>(rows)), IM_COL32(0, 0, 0, 255));
		dl->AddCircleFilled(ImVec2(x0 + bh * 0.6f, cy), bh * 0.22f, IM_COL32(230, 40, 50, 255));
		dl->AddText(font, fs, ImVec2(x0 + bh * 1.0f, cy - fs * 0.6f), IM_COL32(230, 40, 50, 255), "REC");
		DrawCombo(dl, cx0, cy, bh * 0.86f, shown, 0, false, cmax, bh);
		if (!message.empty())
		{
			const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, message.c_str());
			dl->AddText(font, fs, ImVec2(x1 - ts.x - bh * 0.4f, cy - ts.y * 0.5f), IM_COL32(120, 230, 120, 255), message.c_str());
		}
		return;
	}

	// Only while the challenge's mission runs and the game shows its own bar.
	// (At success the game clears the "fight runs" flag; the bar stays and says CLEAR.)
	const bool done = (ReadEE32(COND0) & 1) != 0;
	if (ReadEE32(GAME_MODE) != 8 || ReadEE32(SCENE) == 14 || ReadEE32(COND0_CHECK) != COMBINATION_CHECK ||
		(!(ReadEE32(GAME_FLAGS) & 0x10) && !done))
	{
		return;
	}
	bool demo;
	{
		std::unique_lock lock(s_mutex);
		demo = s_demo_running;
	}
	std::erase_if(ch.steps, [](const Step& st) { return st.id == NEVER_MATCHES; });
	const u32 progress = std::min<u32>(s_progress.load(std::memory_order_relaxed), static_cast<u32>(CheckedSteps(ch)));

	// The game's bar: a black band over the full width, rows 31-57 of a 620 line picture. A long combo wraps:
	// the band grows by one such row per extra line; the challenge name stays at the right of the first row.
	const float top = y0 + h * (31.0f / 620.0f);
	const float bh = h * (27.0f / 620.0f);
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	const float cy = top + bh * 0.5f;
	ImFont* font = ImGui::GetFont();
	const float fs = bh * 0.55f;
	// A combo longer than the bar's rows scrolls with the progress and shows "done / moves" in the title.
	const u32 moves = static_cast<u32>(CheckedSteps(ch));
	const bool button_test = s_button_test.load(std::memory_order_relaxed);
	const bool test_done = button_test && progress >= moves && moves > 0;
	std::string title = demo ? fmt::format("DEMO  -  {}", ch.name) :
						button_test ? fmt::format("BUTTON TEST  -  {}", test_done ? "ALL RECOGNISED" : ch.name.c_str()) :
						done ? fmt::format("{}  -  CLEAR", ch.name) : ch.name;
	const float cx0 = x0 + w * (12.0f / 827.0f);
	ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, title.c_str());
	float cmax = std::max(x1 - ts.x - bh * 0.9f, x0 + w * 0.5f);
	if (ComboRows(ch.steps, cx0, cmax, bh * 0.86f) > MAX_BAR_ROWS)
	{
		title = fmt::format("{}  {}/{}", title, done ? moves : progress, moves);
		ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, title.c_str());
		cmax = std::max(x1 - ts.x - bh * 0.9f, x0 + w * 0.5f);
	}
	u32 shown_progress = progress;
	const std::vector<Step> shown = WindowSteps(ch.steps, cx0, cmax, bh * 0.86f, &shown_progress);
	const int rows = ComboRows(shown, cx0, cmax, bh * 0.86f);
	dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, top + bh * static_cast<float>(rows)), IM_COL32(0, 0, 0, 255));
	DrawCombo(dl, cx0, cy, bh * 0.86f, shown, shown_progress, done, cmax, bh);
	const float tx = std::max(cmax + bh * 0.5f, x1 - ts.x - bh * 0.4f);
	dl->AddText(font, fs, ImVec2(tx, cy - ts.y * 0.5f), (done || test_done) ? IM_COL32(120, 230, 120, 255) : IM_COL32(200, 162, 74, 255),
		title.c_str());
}
