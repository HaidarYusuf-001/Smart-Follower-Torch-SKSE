#include "Input.h"

#include "Settings.h"
#include "Torch.h"

namespace Input
{
	namespace
	{
		// Keys that are currently held (needed to know whether the modifier is down).
		std::unordered_set<std::uint32_t> g_down;

		class Sink : public RE::BSTEventSink<RE::InputEvent*>
		{
		public:
			static Sink* GetSingleton()
			{
				static Sink s;
				return std::addressof(s);
			}

			RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if (!a_event) {
					return RE::BSEventNotifyControl::kContinue;
				}

				const auto& cfg = Settings::Get();
				for (auto* e = *a_event; e; e = e->next) {
					if (e->GetEventType() != RE::INPUT_EVENT_TYPE::kButton) continue;
					const auto* b = e->AsButtonEvent();
					if (!b || b->GetDevice() != RE::INPUT_DEVICE::kKeyboard) continue;

					const auto code = b->GetIDCode();

					// Track which keys are down, so a modifier can be checked.
					if (b->IsPressed()) g_down.insert(code);
					else if (b->Value() == 0.0F) g_down.erase(code);

					if (!cfg.hotkeyEnabled || cfg.hotkeyKey == 0 || !b->IsDown()) continue;
					if (code != static_cast<std::uint32_t>(cfg.hotkeyKey)) continue;
					if (cfg.hotkeyModifier != 0 && !g_down.contains(static_cast<std::uint32_t>(cfg.hotkeyModifier))) continue;

					// Not while a menu, the console or a loading screen is open (typing, rebinding, ...).
					if (auto* ui = RE::UI::GetSingleton(); !ui || ui->GameIsPaused()) continue;

					Torch::ToggleManualOff();
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	void Register()
	{
		static bool done = false;
		if (done) return;
		if (auto* mgr = RE::BSInputDeviceManager::GetSingleton()) {
			mgr->AddEventSink(Sink::GetSingleton());
			done = true;
			logger::info("Hotkey listener registered.");
		}
	}
}
