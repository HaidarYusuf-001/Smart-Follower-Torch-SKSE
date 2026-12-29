#pragma once

#include "Settings.h"
#include "Zone.h"

// Per-follower torch control. Everything runs on the main thread (through SKSE tasks),
// except the functions marked "any thread".
namespace Torch
{
	// What the player asked for a specific follower (saved in the INI).
	enum class Mode
	{
		Automatic,  // follow the zone rules
		Never,      // never holds a torch; any torch is taken away
		Ignore      // hands off: the plugin never touches this follower's equipment
	};

	// ---- Diagnostics shown on the menu's "Status" page --------------------
	struct FollowerInfo
	{
		std::string   name;
		RE::FormID    id{ 0 };
		std::string   baseSpec;  // "Plugin.esp|0x00ABCDEF" of the base NPC; empty for generated actors (cannot be saved)
		Mode          mode{ Mode::Automatic };
		Zone::Verdict verdict{ Zone::Verdict::Neutral };  // the EFFECTIVE verdict (after combat rules and the torch limit)
		bool          holdingTorch{ false };
		bool          visualOnly{ false };  // a torch is still visible although none is equipped
		std::string   note;  // e.g. "torch limit", "two-handed weapon / bow", "settling after loading / teleport"
	};

	// A saved per-follower rule (also shown for followers that are not nearby).
	struct RuleInfo
	{
		std::string name;
		std::string spec;
		Mode        mode{ Mode::Never };
	};

	struct Snapshot
	{
		bool          valid{ false };
		bool          enabled{ true };
		bool          manualOff{ false };  // "all follower torches off" is active
		std::string   cellName;
		RE::FormID    cellID{ 0 };
		std::string   cellSpec;  // "Plugin.esp|0x00ABCDEF", empty if unknown
		std::string   locationName;
		std::string   locationSpec;
		Zone::Result  zone;
		std::vector<FollowerInfo> followers;
		std::vector<RuleInfo>     rules;
	};

	// ---- Lifecycle ---------------------------------------------------------
	void Init();   // load settings, resolve forms (call on kDataLoaded)
	void Reset();  // clear per-actor state (load game / new game)
	void Update(); // one evaluation cycle

	// ---- Settings plumbing (main thread) ------------------------------------
	void ReloadSettingsFromIni();
	void ApplySettings(Settings a_new, bool a_save);
	[[nodiscard]] int PollMs();  // any thread

	// ---- Manual "all follower torches off" switch (any thread) ----------------
	void               ToggleManualOff();
	void               SetManualOff(bool a_off);
	[[nodiscard]] bool IsManualOff();

	// Runs the torch repair cycle on all current followers, even if no problem is detected (any thread).
	void RequestFix();

	// ---- Events / diagnostics (any thread) ---------------------------------
	void OnTorchEquipped(RE::FormID a_actorID);
	[[nodiscard]] Snapshot GetSnapshot();
}
