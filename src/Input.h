#pragma once

// Keyboard hotkey that toggles "all follower torches off" <-> automatic.
// The key and an optional modifier key are DirectInput scan codes chosen in the menu (see Settings).
namespace Input
{
	// Safe to call more than once; call on kInputLoaded and again on kDataLoaded.
	void Register();
}
