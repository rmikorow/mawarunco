// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <string>
#include <string_view>

class Error;

// Rollback netplay on top of GGRS (3rdparty/ggrs-capi) and the rollback core (Rollback.h).
//
// The session runs on the CPU thread at frame boundaries: the CPU loop exits after every input poll,
// then the GGRS requests of the frame are answered in order (save, load, advance). An advance sets
// the inputs of both ports and lets the CPU emulate exactly one frame; further advances in the same
// list are resimulated frames (no frame limiter, presentation or audio). While the session has to
// wait (peers synchronizing, remote input too far behind, time synchronization), the CPU does not run.
//
// Player handle = controller port. The local player's input always comes from the host controller of
// port 1 and is injected on the port of the local player handle.
namespace Netplay
{
	/// Sets the session to start once the VM runs (command line "-netplay <spec>"). Specs:
	///   "host[=7000][,delay=1][,rollback=2]"         player 1, needs the UDP port forwarded
	///   "join=203.0.113.5[:7000][,delay=1][,rollback=2]"  player 2, no port forwarding needed
	///   "port=7000,remote=127.0.0.1:7001,player=0[,delay=1][,rollback=2][,desync=60][,sparse=1][,testinput=1]"
	///   "synctest[,distance=2][,delay=0]"  (local determinism test, no network)
	bool SetLaunchOptions(std::string_view spec, Error* error);

	/// True while a session runs or is about to start.
	bool IsActive();

	/// True once both peers are connected and the session runs (any thread).
	bool IsConnected();
	/// Spectators watching the local player's match (host side, any thread).
	u32 SpectatorCount();
	/// Host waiting in a lobby room: the address ("ip:port") the joiner will come from, told by the lobby. The
	/// game sends small packets there so the joiner gets through the host's router (no port forwarding).
	/// Any thread; an empty address clears it.
	void SetPunchTarget(std::string address);
	/// UDP port for joining through the lobby: `preferred` (the netplay port) if it is free, else any free
	/// port; 0 if none.
	int PickJoinPort(int preferred);
	/// Asks STUN servers which public port the free local UDP port gets (routers with carrier-grade NAT
	/// change it), for the lobby. Blocking (DNS, up to about a second): call it from a worker thread.
	/// Returns the public port, 0 without an answer, < 0 if the port is not free. `symmetric` (may be null)
	/// is set if the router picks a new port per destination (then the punching cannot reach this side).
	int ProbePublicPort(int local_port, bool* symmetric);
	/// The public port of the game's netplay socket as STUN servers see it (0 while unknown), for the host's
	/// lobby heartbeat. Any thread.
	int GetPublicPort();
	/// Host in a running match: a spectator the lobby announced ("ip:port"); the game opens the way through
	/// the host's router for it (30 s). Any thread.
	void AddSpectatorPunch(std::string address);

	/// Numbers for the performance report (CPU thread). Returns false without a running session.
	struct PerfInfo
	{
		u64 rollbacks = 0;
		u64 ping_ms = 0;
		bool desync = false;
	};
	bool GetPerfInfo(PerfInfo* info);

	/// Called before Cpu->Execute(). Returns false while the CPU must not run (waiting for the peer).
	bool BeforeExecute();

	/// Called from the input poll (inside the vsync event): requests a CPU loop exit.
	void OnInputPolled();

	/// Called after Cpu->Execute() returned: answers the pending GGRS requests.
	void OnExecutionExited();

	/// Ends the session (VM shutdown, reset, state load). The game sees host input again.
	void Stop();
} // namespace Netplay
