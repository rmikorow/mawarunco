// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Rollback/BootShortcut.h"
#include "Rollback/Challenges.h"
#include "Rollback/FucButtons.h"
#include "Rollback/FucNames.h"
#include "Rollback/Netplay.h"
#include "Rollback/Rollback.h"

#include "GS/GS.h"
#include "Host.h"
#include "IconsFontAwesome.h"
#include "Memory.h"
#include "MTGS.h"
#include "R5900.h"
#include "VMManager.h"
#include "VUmicro.h"
#include "vtlb.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"
#include "common/Timer.h"

#include "fmt/format.h"

#define XXH_STATIC_LINKING_ONLY 1
#define XXH_INLINE_ALL 1
#include "xxhash.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

extern u32 g_write_watch_lo;
extern u32 g_write_watch_len;
extern u64 g_write_watch_value;

namespace BootShortcut
{
	enum class StepKind
	{
		Wait,
		Press,
		Poke,
		Shot,
		DumpRam,
		Names,
		Watch,
		Log,
		Challenge,
		Note,
		PosMark,
		PosReset,
		StateMark,
		StateReset,
		Portrait,
	};

	struct Step
	{
		StepKind kind = StepKind::Wait;
		u32 frames = 0;      // Wait, Press
		u32 port = 0;        // Press
		u16 pressed = 0;     // Press: button bits (set = pressed)
		u32 addr = 0;        // Poke
		u32 value = 0;       // Poke
		u32 size = 0;        // Poke: 1, 2 or 4 bytes
		std::string text;    // Challenge: CHAR:N (tests), empty = the challenge chosen in the launcher
	};

	struct Script
	{
		std::vector<Step> steps;
		u32 shot_interval = 0;
		bool slow = false;
	};

	// Fate/unlimited codes (SLPM-55108): power-on to a main menu entry, all characters unlocked.
	// Every wait has a wide margin: the game waits at each prompt, so pressing later is safe, and a
	// slightly different boot timing (e.g. another BIOS) must not make a press miss.
	// Main menu wheel, ARCADE selected first: ARCADE, VS-CPU, VS-2P, WATCH, TUTORIAL, PRACTICE, ???,
	// MISSION, EXTRA, OPTION.
	static std::string FucMenuScript(int downs)
	{
		// "No memory card. Start without saving?" (shown at about frame 540): cursor to "yes", confirm.
		std::string s = "w900 LEFT w20 CIRCLE w300";
		// Logos are not skippable; START skips the intro movie and the title screen. On the main menu START
		// does nothing, so keep pressing it until the menu is certainly reached (about 1300 frames).
		for (int i = 0; i < 45; i++)
			s += " START w40";
		// Unlock all characters: flags 0x200-0x212 of the game's progress bitfield, both in the active
		// copy (0x523850) and in the copy that would be saved (0x523a40); byte 0x43 keeps its other flags.
		s += " poke32:523890=ff07ffff poke32:523a80=ff07ffff";
		// Select the entry, then wait for its character select.
		s += " w120";
		for (int i = 0; i < downs; i++)
			s += " DOWN w20";
		s += " CIRCLE w500";
		return s;
	}

	/// Built-in script by name, empty if the name is not a built-in one.
	static std::string BuiltinScript(std::string_view name);

	static FucNames::Name s_test_name2 = {}; // tests: player 2's name for the name= step
	static std::optional<Script> s_pending;
	static bool s_cards_off = false; // from the request until the VM shuts down
	static Script s_script;
	static bool s_running = false;
	static size_t s_step = 0;
	static u32 s_step_frame = 0; // frames spent in the current step
	// statemark / statereset: the snapshot, and the step waiting for the CPU loop to exit (none: Wait).
	static std::unique_ptr<Rollback::Snapshot> s_state;
	static StepKind s_state_op = StepKind::Wait;
	static u32 s_frame = 0;      // frames since the shortcut started
	static Common::Timer s_timer;

	static bool EqualNoCase(std::string_view a, std::string_view b)
	{
		return a.size() == b.size() && StringUtil::Strncasecmp(a.data(), b.data(), a.size()) == 0;
	}

	static bool Parse(std::string_view text, Script* out, Error* error);
	static std::optional<u16> ParseButtons(std::string_view text);
	static void Begin();
	static void Finish();
	static void ApplyFlags(bool on);
	static void Screenshot();
	static std::string StateHash();
} // namespace BootShortcut

std::optional<u16> BootShortcut::ParseButtons(std::string_view text)
{
	// Bit = position in Pad::FrameInput::buttons (active low there).
	static constexpr struct
	{
		const char* name;
		u8 bit;
	} names[] = {{"L2", 0}, {"R2", 1}, {"L1", 2}, {"R1", 3}, {"TRIANGLE", 4}, {"CIRCLE", 5}, {"CROSS", 6},
		{"SQUARE", 7}, {"SELECT", 8}, {"L3", 9}, {"R3", 10}, {"START", 11}, {"UP", 12}, {"RIGHT", 13},
		{"DOWN", 14}, {"LEFT", 15}};

	u16 pressed = 0;
	for (const std::string_view name : StringUtil::SplitString(text, '+', true))
	{
		bool found = false;
		for (const auto& n : names)
		{
			if (EqualNoCase(name, n.name))
			{
				pressed |= static_cast<u16>(1u << n.bit);
				found = true;
				break;
			}
		}
		if (!found)
			return std::nullopt;
	}
	return pressed ? std::optional<u16>(pressed) : std::nullopt;
}

bool BootShortcut::Parse(std::string_view text, Script* out, Error* error)
{
	Script script;
	std::string normalized(text);
	for (char& c : normalized)
	{
		if (c == ';' || c == '\t' || c == '\n' || c == '\r')
			c = ' ';
	}
	// Repetition for long test scripts (the command line is limited): "[ steps ]*N" repeats the steps N times
	// (not nested).
	for (size_t open; (open = normalized.find('[')) != std::string::npos;)
	{
		const size_t close = normalized.find("]*", open);
		if (close == std::string::npos)
		{
			Error::SetString(error, "Boot shortcut: '[' without ']*N'");
			return false;
		}
		size_t end = close + 2;
		while (end < normalized.size() && normalized[end] >= '0' && normalized[end] <= '9')
			end++;
		const std::optional<u32> count = StringUtil::FromChars<u32>(std::string_view(normalized).substr(close + 2, end - close - 2));
		if (!count.has_value() || *count == 0 || *count > 10000)
		{
			Error::SetString(error, "Boot shortcut: bad repeat count after ']*'");
			return false;
		}
		const std::string body = " " + normalized.substr(open + 1, close - open - 1) + " ";
		std::string expanded;
		expanded.reserve(body.size() * *count);
		for (u32 i = 0; i < *count; i++)
			expanded += body;
		normalized = normalized.substr(0, open) + expanded + normalized.substr(end);
	}

	for (const std::string_view token : StringUtil::SplitString(normalized, ' ', true))
	{
		auto fail = [&](std::string_view why) {
			Error::SetString(error, fmt::format("Boot shortcut: {} in '{}'", why, token));
			return false;
		};

		Step step;
		if (token == "dumpram")
		{
			step.kind = StepKind::DumpRam;
		}
		else if (token == "shot")
		{
			step.kind = StepKind::Shot;
		}
		else if (token == "portrait")
		{
			step.kind = StepKind::Portrait;
		}
		else if (token == "posmark" || token == "posreset")
		{
			// Research (Fate/unlimited codes): remember both fighters' positions / put them back there, so
			// every move of a survey starts from the same spot and side.
			step.kind = (token == "posmark") ? StepKind::PosMark : StepKind::PosReset;
		}
		else if (token == "statemark" || token == "statereset")
		{
			// Research: remember the whole emulator state (in memory, like a rollback snapshot) / go back to
			// it. A move survey starts every move from exactly the same moment: same spot, same side (the
			// game keeps its own side after a move that crossed over), same gauge.
			step.kind = (token == "statemark") ? StepKind::StateMark : StepKind::StateReset;
		}
		else if (token.starts_with("note="))
		{
			// Research: a marker in the log ('_' for spaces), e.g. before each move of a move ID survey.
			step.kind = StepKind::Note;
			step.text = std::string(token.substr(5));
			std::replace(step.text.begin(), step.text.end(), '_', ' ');
		}
		else if (token.starts_with("name2="))
		{
			// Player 2's name for HUD tests (offline); applied by the next name= step.
			s_test_name2 = FucNames::ToName(token.substr(6));
			continue;
		}
		else if (token.starts_with("name="))
		{
			// Local player name for the fight HUD (offline tests; the launcher sets it directly). Also a step:
			// writes the HUD patch with the name for P1 when reached (after the game has booted).
			FucNames::SetLocal(token.substr(5));
			step.kind = StepKind::Names;
		}
		else if (token == "challenge" || token.starts_with("challenge="))
		{
			// Installs the chosen challenge (Challenges::SetPending) into the game. Tests: challenge=CHAR:N
			// picks the N-th challenge of the character from the challenges folder ('_' for spaces).
			if (token.starts_with("challenge="))
				step.text = token.substr(10);
			step.kind = StepKind::Challenge;
		}
		else if (token.starts_with("log32:"))
		{
			// Research: logs the 32-bit value at ADDR (hex).
			const std::optional<u32> addr = StringUtil::FromChars<u32>(token.substr(6), 16);
			if (!addr)
				return fail("bad log32");
			step.kind = StepKind::Log;
			step.addr = *addr;
			step.size = 1; // direct, no pointer
		}
		else if (token.starts_with("logp:"))
		{
			// Research: logs the 32-bit value at *(u32*)PTR + OFF (hex), e.g. a field of the fighter.
			const std::vector<std::string_view> parts = StringUtil::SplitString(token.substr(5), ':', false);
			const std::optional<u32> ptr = StringUtil::FromChars<u32>(parts[0], 16);
			const std::optional<u32> off = (parts.size() > 1) ? StringUtil::FromChars<u32>(parts[1], 16) : std::optional<u32>(0);
			if (!ptr || !off)
				return fail("bad logp");
			step.kind = StepKind::Log;
			step.addr = *ptr;
			step.value = *off;
		}
		else if (token.starts_with("watch="))
		{
			// Research: log EE writes into ADDR..ADDR+LEN (hex) with the writing code (EE interpreter only).
			// watch=ADDR[:LEN[:VALUE]] (hex): VALUE limits the log to writes of that value.
			const std::vector<std::string_view> parts = StringUtil::SplitString(token.substr(6), ':', false);
			const std::optional<u32> lo = StringUtil::FromChars<u32>(parts[0], 16);
			const std::optional<u32> len = (parts.size() > 1) ? StringUtil::FromChars<u32>(parts[1], 16) : std::optional<u32>(4);
			const std::optional<u32> val = (parts.size() > 2) ? StringUtil::FromChars<u32>(parts[2], 16) : std::optional<u32>(0xffffffffu);
			if (!lo || !len || !val)
				return fail("bad watch range");
			step.kind = StepKind::Watch;
			step.addr = *lo;
			step.value = *len;
			step.size = *val;
		}
		else if (token == "slow")
		{
			script.slow = true;
			continue;
		}
		else if (token.starts_with("shots="))
		{
			const std::optional<u32> n = StringUtil::FromChars<u32>(token.substr(6));
			if (!n.has_value() || *n == 0)
				return fail("bad interval");
			script.shot_interval = *n;
			continue;
		}
		else if (token.starts_with("poke"))
		{
			const size_t colon = token.find(':');
			const size_t eq = token.find('=');
			if (colon == std::string_view::npos || eq == std::string_view::npos || eq < colon)
				return fail("expected pokeN:addr=value");
			const std::string_view width = token.substr(4, colon - 4);
			step.size = (width == "8") ? 1 : (width == "16") ? 2 : (width == "32") ? 4 : 0;
			const std::optional<u32> addr = StringUtil::FromChars<u32>(token.substr(colon + 1, eq - colon - 1), 16);
			const std::optional<u32> value = StringUtil::FromChars<u32>(token.substr(eq + 1), 16);
			if (step.size == 0 || !addr.has_value() || !value.has_value() || *addr >= Ps2MemSize::MainRam)
				return fail("bad poke");
			step.kind = StepKind::Poke;
			step.addr = *addr;
			step.value = *value;
		}
		else if (token.size() > 1 && token[0] == 'w' && token[1] >= '0' && token[1] <= '9')
		{
			const std::optional<u32> n = StringUtil::FromChars<u32>(token.substr(1));
			if (!n.has_value())
				return fail("bad wait");
			step.kind = StepKind::Wait;
			step.frames = *n;
		}
		else
		{
			std::string_view rest = token;
			if (rest.starts_with("2."))
			{
				step.port = 1;
				rest = rest.substr(2);
			}
			else if (rest.starts_with("1."))
			{
				rest = rest.substr(2);
			}
			step.frames = 3;
			if (const size_t colon = rest.find(':'); colon != std::string_view::npos)
			{
				const std::optional<u32> n = StringUtil::FromChars<u32>(rest.substr(colon + 1));
				if (!n.has_value() || *n == 0)
					return fail("bad press length");
				step.frames = *n;
				rest = rest.substr(0, colon);
			}
			const std::optional<u16> buttons = ParseButtons(rest);
			if (!buttons.has_value())
				return fail("unknown token or button");
			step.kind = StepKind::Press;
			step.pressed = *buttons;
		}
		script.steps.push_back(step);
	}

	*out = std::move(script);
	return true;
}

std::string BootShortcut::BuiltinScript(std::string_view name)
{
	if (EqualNoCase(name, "vs2p"))
		return FucMenuScript(2); // "Vs. 2P" character select
	if (EqualNoCase(name, "practice"))
		return FucMenuScript(5); // "Practice" character select
	return {};
}

bool BootShortcut::Request(std::string_view script, Error* error)
{
	Script parsed;
	std::string builtin = BuiltinScript(script);
	const bool practice = script.starts_with("practice:");
	if (builtin.empty() && (script.starts_with("mission:") || practice))
	{
		// Tests: "mission:CHAR <steps>" = power-on to the character's mission select screen, then the steps.
		// "practice:CHAR <steps>" = power-on to a practice fight of the character (opponent and stage: defaults).
		const size_t prefix = practice ? 9 : 8;
		const size_t space = script.find(' ');
		std::string who(script.substr(prefix, space == std::string_view::npos ? std::string_view::npos : space - prefix));
		std::replace(who.begin(), who.end(), '_', ' ');
		std::string boot = Challenges::BootScript(Challenges::FindCharacter(who), practice ? 5 : 7);
		if (practice && !boot.empty())
			boot += " CIRCLE w100 CIRCLE w400 CIRCLE w300 w600";
		if (!boot.empty())
			builtin = boot + (space == std::string_view::npos ? std::string() : std::string(script.substr(space)));
	}
	if (!Parse(builtin.empty() ? script : std::string_view(builtin), &parsed, error))
		return false;
	s_pending = std::move(parsed);
	// The script expects the game's "no memory card" prompt, so the cards stay off for the whole session
	// (also offline, where the card contents would differ between machines).
	s_cards_off = true;
	return true;
}

std::string BootShortcut::MenuScript(int downs)
{
	return FucMenuScript(downs);
}

bool BootShortcut::MemoryCardsOff()
{
	return s_cards_off;
}

void BootShortcut::OnShutdown()
{
	Abort();
	s_cards_off = false;
}

bool BootShortcut::IsActive()
{
	return s_running || s_pending.has_value();
}

bool BootShortcut::IsRunning()
{
	return IsActive();
}

void BootShortcut::ApplyFlags(bool on)
{
	const bool fast = on && !s_script.slow;
	Rollback::g_skip_throttle = fast;
	Rollback::g_skip_audio = fast;
}

void BootShortcut::Begin()
{
	s_script = std::move(*s_pending);
	s_pending.reset();

	// Port 2 may be empty offline; netplay checks both ports itself when its session starts.
	Error error;
	if (!Rollback::BeginInputInjection(&error, false))
	{
		Console.Error(fmt::format("Boot shortcut: {}", error.GetDescription()));
		Host::AddIconOSDMessage("BootShortcut", ICON_FA_TRIANGLE_EXCLAMATION,
			fmt::format("Boot shortcut: {}", error.GetDescription()), Host::OSD_ERROR_DURATION);
		return;
	}

	s_running = true;
	s_step = 0;
	s_step_frame = 0;
	s_frame = 0;
	s_timer.Reset();
	ApplyFlags(true);
	Console.WriteLn(fmt::format("Boot shortcut: started ({} steps)", s_script.steps.size()));
	Host::AddIconOSDMessage("BootShortcut", ICON_FA_FORWARD, "Starting the game ...", Host::OSD_INFO_DURATION);
}

void BootShortcut::Finish()
{
	s_state.reset();
	s_state_op = StepKind::Wait;
	// Offline: the local player's in-game button layout for player 1 (player 2 keeps the default). In
	// netplay both peers write both layouts at the start of the session instead (Netplay handshake).
	if (!Netplay::IsActive())
	{
		FucButtons::Write(0, FucButtons::GetLocal());
		FucNames::Apply(FucNames::GetLocal(), FucNames::Name{});
		Console.WriteLn(fmt::format("Boot shortcut: P1 button layout {}", FucButtons::ToString(FucButtons::GetLocal())));
	}

	ApplyFlags(false);
	Rollback::EndInputInjection();
	s_running = false;
	VMManager::Internal::ResetFrameLimiter();
	Console.WriteLn(fmt::format("BOOT SHORTCUT done: frame {}, {:.2f} s, state {}", s_frame,
		s_timer.GetTimeSeconds(), StateHash()));
	Host::RemoveKeyedOSDMessage("BootShortcut");
}

void BootShortcut::Abort()
{
	s_pending.reset();
	if (!s_running)
		return;
	ApplyFlags(false);
	Rollback::EndInputInjection();
	s_running = false;
	s_state.reset();
	s_state_op = StepKind::Wait;
	Console.WriteLn(fmt::format("Boot shortcut: aborted at frame {}", s_frame));
}

void BootShortcut::Screenshot()
{
	const std::string dir = Path::Combine(EmuFolders::Logs, "bootshortcut");
	FileSystem::EnsureDirectoryExists(dir.c_str(), true);
	std::string path = Path::Combine(dir, fmt::format("f{:05}.png", s_frame));
	MTGS::RunOnGSThread([path = std::move(path)]() { GSQueueSnapshot(path, 0); });
}

std::string BootShortcut::StateHash()
{
	// Gameplay-relevant memory, as compared by netplay's desync detection.
	XXH3_state_t* state = XXH3_createState();
	XXH3_128bits_reset(state);
	XXH3_128bits_update(state, eeMem->Main, Ps2MemSize::MainRam);
	XXH3_128bits_update(state, eeMem->Scratch, sizeof(eeMem->Scratch));
	XXH3_128bits_update(state, iopMem->Main, Ps2MemSize::IopRam);
	XXH3_128bits_update(state, vuRegs[0].Mem, VU0_MEMSIZE);
	XXH3_128bits_update(state, vuRegs[1].Mem, VU1_MEMSIZE);
	const XXH128_hash_t h = XXH3_128bits_digest(state);
	XXH3_freeState(state);
	// EE RAM alone as well: it tells whether a difference is in the game's memory or elsewhere.
	const XXH64_hash_t ee = XXH3_64bits(eeMem->Main, Ps2MemSize::MainRam);
	return fmt::format("{:016x}{:016x} (EE RAM {:016x})", h.high64, h.low64, ee);
}

void BootShortcut::OnExecutionExited()
{
	const StepKind op = std::exchange(s_state_op, StepKind::Wait);
	if (op == StepKind::Wait || !s_running)
		return;
	Error error;
	if (op == StepKind::StateMark)
	{
		if (!s_state)
			s_state = std::make_unique<Rollback::Snapshot>();
		if (!Rollback::Save(*s_state, &error))
			Console.Error(fmt::format("Boot shortcut: statemark failed: {}", error.GetDescription()));
	}
	else if (!s_state)
	{
		Console.Error("Boot shortcut: statereset without statemark");
	}
	else if (!Rollback::Load(*s_state, &error))
	{
		Console.Error(fmt::format("Boot shortcut: statereset failed: {}", error.GetDescription()));
	}
	s_step++;
	s_step_frame = 0;
}

void BootShortcut::OnInputPolled()
{
	if (s_pending.has_value())
		Begin();
	if (!s_running)
		return;

	if (s_script.shot_interval && (s_frame % s_script.shot_interval) == 0)
		Screenshot();

	// Run the steps that take no frame (pokes, screenshots), then set this frame's input.
	Rollback::PadInput input[Rollback::NUM_PORTS] = {};
	for (;;)
	{
		if (s_step >= s_script.steps.size())
		{
			Finish();
			return;
		}

		const Step& step = s_script.steps[s_step];
		if (step.kind == StepKind::Poke)
		{
			if (step.size == 1)
				memWrite8(step.addr, static_cast<u8>(step.value));
			else if (step.size == 2)
				memWrite16(step.addr, static_cast<u16>(step.value));
			else
				memWrite32(step.addr, step.value);
			s_step++;
			continue;
		}
		if (step.kind == StepKind::Challenge)
		{
			if (step.text.starts_with("demomode:"))
			{
				// Tests: challenge mode with the N-th challenge of the character, playing its demo (as the launcher's
				// "Play demo"); the boot shortcut has to end on the character's mission select screen.
				const std::string rest = step.text.substr(9);
				const size_t colon = rest.rfind(':');
				std::string who = rest.substr(0, colon);
				std::replace(who.begin(), who.end(), '_', ' ');
				const u32 n = (colon == std::string::npos) ? 1 : StringUtil::FromChars<u32>(rest.substr(colon + 1)).value_or(1);
				const std::string character = Challenges::FindCharacter(who);
				std::vector<Challenges::Challenge> all = Challenges::LoadFolder(Challenges::Folder(), nullptr);
				u32 seen = 0;
				for (const Challenges::Challenge& c : all)
				{
					if (c.character == character && ++seen == n)
					{
						Challenges::SetMode(all, c);
						Challenges::SetDemo(true);
						break;
					}
				}
				s_step++;
				continue; // nothing to install now: challenge mode starts it from the mission select screen
			}
			else if (step.text == "movelog")
			{
				Challenges::SetMoveLog(true);
			}
			else if (step.text.starts_with("record:"))
			{
				// Tests: record combos in the character's combination mission.
				std::string who = step.text.substr(7);
				std::replace(who.begin(), who.end(), '_', ' ');
				Challenges::StartRecording(Challenges::FindCharacter(who));
			}
			else if (!step.text.empty())
			{
				// Tests: the N-th challenge of the character from the challenges folder ('_' for spaces).
				const size_t colon = step.text.rfind(':');
				std::string who = step.text.substr(0, colon);
				std::replace(who.begin(), who.end(), '_', ' ');
				const u32 n = (colon == std::string::npos) ? 1 : StringUtil::FromChars<u32>(step.text.substr(colon + 1)).value_or(0);
				const std::string character = Challenges::FindCharacter(who);
				std::vector<std::string> problems;
				u32 seen = 0;
				for (const Challenges::Challenge& c : Challenges::LoadFolder(Challenges::Folder(), &problems))
				{
					if (c.character == character && ++seen == n)
					{
						Challenges::SetPending(c);
						break;
					}
				}
				for (const std::string& p : problems)
					Console.Warning(fmt::format("Challenges: {}", p));
			}
			Challenges::Install();
			s_step++;
			continue;
		}
		if (step.kind == StepKind::PosMark || step.kind == StepKind::PosReset)
		{
			// Fighter slots: 10 pointers 8 bytes apart, fighter + 4 = port, + 0x460 = position (x, y, z).
			static u32 s_pos[2][3] = {};
			bool done[2] = {};
			for (u32 i = 0; i < 10; i++)
			{
				const u32 f = memRead32(0x51c874 + i * 8);
				const u32 port = f ? memRead32(f + 4) : 2;
				if (port > 1 || done[port])
					continue; // the first entry of a port is the fighter
				done[port] = true;
				for (u32 k = 0; k < 3; k++)
				{
					if (step.kind == StepKind::PosMark)
						s_pos[port][k] = memRead32(f + 0x460 + k * 4);
					else
						memWrite32(f + 0x460 + k * 4, s_pos[port][k]);
				}
			}
			s_step++;
			continue;
		}
		if (step.kind == StepKind::StateMark || step.kind == StepKind::StateReset)
		{
			// Snapshots only outside the CPU loop: leave it after this frame, OnExecutionExited does the rest
			// (and moves on to the next step). This frame runs with no buttons pressed.
			if (s_state_op == StepKind::Wait)
			{
				s_state_op = step.kind;
				Cpu->ExitExecution();
			}
			break;
		}
		if (step.kind == StepKind::Note)
		{
			Console.WriteLn(fmt::format("BOOT NOTE frame {}: {}", s_frame, step.text));
			s_step++;
			continue;
		}
		if (step.kind == StepKind::Log)
		{
			const u32 base = (step.size == 1) ? step.addr : memRead32(step.addr);
			const u32 value = (step.size == 1) ? memRead32(step.addr) : (base ? memRead32(base + step.value) : 0);
			Console.WriteLn(fmt::format("BOOT LOG frame {}: [{:08x}]+{:x} = {} ({:#x})", s_frame, step.addr, step.value, value, value));
			s_step++;
			continue;
		}
		if (step.kind == StepKind::Watch)
		{
			g_write_watch_lo = step.addr;
			g_write_watch_len = step.value;
			g_write_watch_value = (step.size == 0xffffffffu) ? ~0ull : step.size;
			Console.WriteLn(fmt::format("Boot shortcut: watching writes to {:08x}+{:x} (frame {})", step.addr, step.value, s_frame));
			s_step++;
			continue;
		}
		if (step.kind == StepKind::Names)
		{
			FucNames::Apply(FucNames::GetLocal(), s_test_name2);
			s_step++;
			continue;
		}
		if (step.kind == StepKind::DumpRam)
		{
			const std::string dir = Path::Combine(EmuFolders::Logs, "bootshortcut");
			FileSystem::EnsureDirectoryExists(dir.c_str(), true);
			FileSystem::WriteBinaryFile(Path::Combine(dir, fmt::format("ee_f{:05}.bin", s_frame)).c_str(), eeMem->Main,
				Ps2MemSize::MainRam);
			s_step++;
			continue;
		}
		if (step.kind == StepKind::Shot)
		{
			Screenshot();
			s_step++;
			continue;
		}
		if (step.kind == StepKind::Portrait)
		{
			Challenges::SavePortrait();
			s_step++;
			continue;
		}
		if (s_step_frame >= step.frames)
		{
			s_step++;
			s_step_frame = 0;
			continue;
		}

		if (step.kind == StepKind::Press)
			input[step.port].buttons = static_cast<u16>(~step.pressed);
		s_step_frame++;
		break;
	}

	for (u32 port = 0; port < Rollback::NUM_PORTS; port++)
		Rollback::SetInput(port, input[port]);
	s_frame++;
}
