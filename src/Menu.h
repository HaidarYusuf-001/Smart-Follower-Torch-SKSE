#pragma once

// In-game settings and diagnostics through SKSE Menu Framework (optional dependency).
// If the framework is not installed, nothing is registered and the INI keeps working as usual.
namespace Menu
{
	// Safe to call more than once. Call on kPostLoad (all plugins are loaded by then) and again on kDataLoaded.
	void Register();
}
