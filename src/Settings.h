#pragma once

// All settings live in Data/SKSE/Plugins/AdaptiveFollowerTorch.ini. The common ones can also be
// edited in-game through SKSE Menu Framework (see Menu.cpp); the technical ones (word lists,
// keyword types, overrides) are INI-only on purpose.
//
// Threading rules:
//  - The live instance (Get()) is only read and written on the game's main thread.
//  - Other threads (the menu runs on the render thread) must use Copy() to read it and
//    Torch::ApplySettings() to change it.
struct Settings
{
	// ---------------------------------------------------------------- [General]
	bool  enabled{ true };
	int   pollMs{ 1000 };             // evaluation interval (ms)
	float followerRadius{ 4000.0f };  // subject radius around the player (game units, ~70 units = 1 m)
	bool  debugLog{ false };          // verbose decisions in the log file
	bool  debugNotify{ false };       // on-screen message whenever the player's cell verdict changes

	// ---------------------------------------------------------------- [Torches]
	int  maxTorchFollowers{ 1 };         // at most this many followers hold a torch at once (0 = unlimited)
	bool allowTorchInCombat{ true };     // in combat: one-handed weapon / magic may hold a torch; two-handed / bow never
	bool forceOverOffhand{ true };       // out of combat: may replace a shield/spell in the left hand with a torch
	bool giveTorchIfMissing{ false };    // add one torch if the follower has none (off: never touches inventories)
	bool skipSneaking{ false };          // do not force a torch while the follower is sneaking
	bool holdEngineEvaluation{ true };   // only for followers the engine keeps re-equipping a torch on: pause its torch logic
	float settleSeconds{ 5.0f };         // after loading, a cell change or a teleport, leave a follower's equipment alone this long

	// -------------------------------------------------------------- [Followers]
	bool includeTeammates{ true };        // Actor::IsPlayerTeammate()
	bool includeFollowerFaction{ true };  // CurrentFollowerFaction (Skyrim.esm 0x05C84E)
	bool includeFollowPackage{ true };    // NPCs currently running a "Follow" package
	std::vector<std::string> extraFactions;  // "Plugin.esp|0x00ABCDEF"
	std::vector<std::string> excludeKeywords{ "ActorTypeAnimal", "ActorTypeDragon", "ActorTypeCreature" };  // editor IDs
	// Per-follower rules (base NPC, "Plugin.esp|0x00ABCDEF"). Set from the Status page of the menu.
	std::vector<std::string> neverTorchActors;  // this follower NEVER holds a torch (we take any torch away)
	std::vector<std::string> ignoredActors;     // hands off: this follower's equipment is never touched at all

	// ---------------------------------------------------------------- [Hotkey]
	// "All follower torches off" toggle. Keys are DirectInput scan codes (0 = not set).
	bool hotkeyEnabled{ true };
	int  hotkeyKey{ 0 };
	int  hotkeyModifier{ 0 };  // optional: this key must be held while pressing hotkeyKey (0 = none)

	// --------------------------------------------------------------- [Exterior]
	float duskShiftHours{ 0.0f };    // shifts the start of "night" (hours)
	float dawnShiftHours{ 0.0f };    // shifts the end of "night" (hours)
	bool  forbidInDaylight{ true };  // daytime in exterior cells: torches forbidden
	bool  litAreaSuppress{ true };   // night, but the exterior cell is very bright (towns): forbidden
	int   litAreaThreshold{ 12 };    // number of light references per exterior cell that counts as "bright"
	bool  noSkyWorldIsDark{ true };  // worldspaces without a sky (Blackreach etc.) count as night

	// --------------------------------------------------------------- [Interior]
	// Decision order for an interior cell (first match wins):
	//   1 cell name words -> 2 lived-in furniture/ownership -> 3 location name words -> 4 location type keywords
	//   -> 5 dungeon models -> 6 parent locations -> 7 sky-lit interior -> 8 lights + ambient.
	// Name words are matched against whole words (plurals and compound words such as "Longhouse" count).
	std::vector<std::string> settlementNameWords{ "house", "home", "homestead", "cabin", "cottage", "lodge", "hut", "manor", "mansion", "palace", "castle",
		"dragonsreach", "dragonreach", "temple", "chapel", "barrack", "headquarters", "quarters", "inn", "tavern", "shop", "store", "market", "stable",
		"smithy", "mill", "farm", "farmhouse", "brewery", "apothecary", "bakery", "blacksmith", "college", "arcanaeum", "museum", "library", "academy",
		"embassy", "consulate" };
	std::vector<std::string> dungeonNameWords{ "mine", "cave", "cavern", "ruin", "dungeon", "crypt", "tomb", "barrow", "catacomb", "sewer", "tunnel",
		"depth", "lair", "den", "hive", "burrow", "grotto", "sanctum", "ratway", "warren", "mausoleum", "hideout", "excavation", "dwemer", "dwarven",
		"falmer", "draugr" };
	// Location type keywords are matched as substrings of the keyword editor IDs, case-insensitive
	// (so "house" matches LocTypeHouse, LocTypePlayerHouse, ...). No exact list of keywords needed.
	std::vector<std::string> settlementTypeWords{ "house", "inn", "store", "shop", "temple", "castle", "palace", "barrack", "dwelling", "guild", "stable" };
	std::vector<std::string> softSettlementTypeWords{ "habitation", "settlement", "city", "town", "farm", "mill" };
	std::vector<std::string> dungeonTypeWords{ "dungeon", "mine", "crypt", "ruin", "automaton", "hive", "lair", "clearable", "shipwreck", "militaryfort",
		"animalden", "giantcamp", "banditcamp", "cave", "draugr", "falmer", "dwarven" };

	float dwellingContentThreshold{ 6.0f };  // furniture/ownership/NPC score that proves "lived-in" (=> FORBID)
	float dungeonModelRatio{ 0.5f };         // share of dungeon models (Meshes\Dungeons\...) that proves "dungeon" (=> FORCE)
	int   litLightCount{ 25 };               // this many placed lights = brightly lit room (=> FORBID)
	int   darkLightCount{ 12 };              // at most this many lights (and dark ambient) = dark room (=> FORCE)
	float litAmbient{ 70.0f };               // ambient brightness (0-255) that counts as bright
	float darkAmbient{ 45.0f };              // ambient brightness (0-255) that counts as dark
	std::string undecided{ "Neutral" };      // nothing conclusive: Neutral | Force | Forbid
	std::vector<std::string> dungeonModelPrefixes{ "dungeons\\" };
	std::vector<std::string> settlementModelPrefixes{ "architecture\\whiterun", "architecture\\windhelm", "architecture\\riften", "architecture\\solitude",
		"architecture\\falkreath", "architecture\\dawnstar", "architecture\\morthal", "architecture\\winterhold" };

	// -------------------------------------------------------------- [Overrides]
	// Overrides always win. Format: "Plugin.esp|0x00ABCDEF" (local FormID, no load-order index).
	std::vector<std::string> forbidCells, forceCells;
	std::vector<std::string> forbidLocations, forceLocations;
	std::vector<std::string> forbidKeywords, forceKeywords;  // location keyword editor IDs

	// Resolved FormIDs (filled by Resolve(); runtime-only, never saved).
	std::unordered_set<RE::FormID> forbidCellIDs, forceCellIDs, forbidLocIDs, forceLocIDs, extraFactionIDs, neverTorchActorIDs, ignoredActorIDs;

	// Live instance (main thread only).
	static Settings& Get();
	// Thread-safe copy of the live instance (for the menu / render thread).
	static Settings Copy();
	// Factory defaults.
	static Settings Defaults();
	// Replace the live instance (main thread only).
	static void Replace(Settings a_new);
	// Read the INI into the live instance. Returns false if the file does not exist (defaults are used).
	static bool LoadFromIni();
	// Convert "Plugin.esp|0x..." entries into FormIDs (call after the data handler is ready).
	static void Resolve();
	// One "Plugin.esp|0x00ABCDEF" entry -> FormID (0 if the plugin is not loaded or the text is malformed).
	static RE::FormID ResolveSpec(const std::string& a_spec);
	// Apply debugLog to the logger.
	static void ApplyLogLevel();
	// Write the live instance to the INI (comments included).
	void Save() const;
};
