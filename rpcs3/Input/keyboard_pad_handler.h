#pragma once

#include "util/types.hpp"
#include "Emu/Io/PadHandler.h"

#include <QWindow>
#include <QKeyEvent>
#include <string>
#include <vector>
#include <unordered_map>

enum mouse : u32
{
	move_left   = 0x05555550,
	move_right  = 0x05555551,
	move_up     = 0x05555552,
	move_down   = 0x05555553,
	wheel_up    = 0x05555554,
	wheel_down  = 0x05555555,
	wheel_left  = 0x05555556,
	wheel_right = 0x05555557,
	button      = 0x80000000
};

// Unique button names for the config files and our pad settings dialog
const std::unordered_map<u32, std::string> mouse_list =
{
	{ Qt::NoButton       , ""             },
	{ mouse::button + static_cast<u32>(Qt::LeftButton)     , "Mouse Left"   },
	{ mouse::button + static_cast<u32>(Qt::RightButton)    , "Mouse Right"  },
	{ mouse::button + static_cast<u32>(Qt::MiddleButton)   , "Mouse Middle" },
	{ mouse::button + static_cast<u32>(Qt::BackButton)     , "Mouse Back"   },
	{ mouse::button + static_cast<u32>(Qt::ForwardButton)  , "Mouse Fwd"    },
	{ mouse::button + static_cast<u32>(Qt::TaskButton)     , "Mouse Task"   },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton4)   , "Mouse 4"      },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton5)   , "Mouse 5"      },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton6)   , "Mouse 6"      },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton7)   , "Mouse 7"      },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton8)   , "Mouse 8"      },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton9)   , "Mouse 9"      },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton10)  , "Mouse 10"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton11)  , "Mouse 11"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton12)  , "Mouse 12"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton13)  , "Mouse 13"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton14)  , "Mouse 14"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton15)  , "Mouse 15"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton16)  , "Mouse 16"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton17)  , "Mouse 17"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton18)  , "Mouse 18"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton19)  , "Mouse 19"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton20)  , "Mouse 20"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton21)  , "Mouse 21"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton22)  , "Mouse 22"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton23)  , "Mouse 23"     },
	{ mouse::button + static_cast<u32>(Qt::ExtraButton24)  , "Mouse 24"     },

	{ mouse::move_left   , "Mouse MLeft"  },
	{ mouse::move_right  , "Mouse MRight" },
	{ mouse::move_up     , "Mouse MUp"    },
	{ mouse::move_down   , "Mouse MDown"  },

	{ mouse::wheel_up    , "Wheel Up"     },
	{ mouse::wheel_down  , "Wheel Down"   },
	{ mouse::wheel_left  , "Wheel Left"   },
	{ mouse::wheel_right , "Wheel Right"  },
};

class keyboard_pad_handler final : public QObject, public PadHandlerBase
{
public:
	bool Init() override;

	keyboard_pad_handler();

	void SetTargetWindow(QWindow* target);
	void processKeyEvent(QKeyEvent* event, bool pressed);
	void keyPressEvent(QKeyEvent* event);
	void keyReleaseEvent(QKeyEvent* event);
	void mousePressEvent(QMouseEvent* event);
	void mouseReleaseEvent(QMouseEvent* event);
	void mouseMoveEvent(QMouseEvent* event);
	void mouseWheelEvent(QWheelEvent* event);

	bool eventFilter(QObject* target, QEvent* ev) override;

	void init_config(cfg_pad* cfg) override;
	std::vector<pad_list_entry> list_devices() override;
	connection get_next_button_press(const std::string& /*padId*/, const pad_callback& /*callback*/, const pad_fail_callback& /*fail_callback*/, gui_call_type /*call_type*/, const std::vector<std::string>& /*buttons*/, const cfg_pad* /*emulation_cfg*/) override { return connection::connected; }
	bool bindPadToDevice(std::shared_ptr<Pad> pad) override;
	void process() override;

	static std::string GetMouseName(const QMouseEvent* event);
	static std::string GetMouseName(u32 button);
	static QStringList GetKeyNames(const QKeyEvent* keyEvent);
	static std::string GetKeyName(const QKeyEvent* keyEvent, bool with_modifiers);
	static std::string GetKeyName(u32 keyCode);
	static std::vector<std::set<u32>> GetKeyCombos(std::string_view cfg_string);
	static u32 GetKeyCode(const QString& keyName);

	static int native_scan_code_from_string(const std::string& key);
	static std::string native_scan_code_to_string(int native_scan_code);

	// Whether any bound pad maps keyboard keys or mouse inputs
	bool is_keyboard_used() const { return m_keyboard_used; }
	bool is_mouse_used() const { return m_mouse_used; }

protected:
	void Key(const u32 code, bool pressed, u16 value = 255);

private:
	QWindow* m_target = nullptr;
	mouse_movement_mode m_mouse_movement_mode = mouse_movement_mode::relative;
	bool m_kb_keys_released = false;
	bool m_mouse_keys_released = false;
	bool m_mouse_move_used = false;
	bool m_mouse_wheel_used = false;
	bool m_keyboard_used = false;
	bool m_mouse_used = false;
	bool get_mouse_lock_state() const;
	void release_all_keys();
	void release_keys(bool release_kb, bool release_mouse);
	static bool is_mouse_code(u32 code);

	std::vector<Pad> m_pads_internal; // Accumulates input until the next poll. Only used for user input!

	// Button Movements
	steady_clock::time_point m_button_time;
	f32 m_analog_lerp_factor  = 1.0f;
	f32 m_trigger_lerp_factor = 1.0f;
	bool m_analog_limiter_toggle_mode = false;
	bool m_pressure_intensity_toggle_mode = false;
	u32 m_pressure_intensity_deadzone = 0;

	// Stick Movements
	steady_clock::time_point m_stick_time;
	f32 m_l_stick_lerp_factor = 1.0f;
	f32 m_r_stick_lerp_factor = 1.0f;
	u32 m_l_stick_multiplier = 100;
	u32 m_r_stick_multiplier = 100;

	// Mouse Movements
	steady_clock::time_point m_last_mouse_move_left;
	steady_clock::time_point m_last_mouse_move_right;
	steady_clock::time_point m_last_mouse_move_up;
	steady_clock::time_point m_last_mouse_move_down;
	int m_deadzone_x = 60;
	int m_deadzone_y = 60;
	double m_multi_x = 2;
	double m_multi_y = 2.5;

	// Mousewheel
	steady_clock::time_point m_last_wheel_move_up;
	steady_clock::time_point m_last_wheel_move_down;
	steady_clock::time_point m_last_wheel_move_left;
	steady_clock::time_point m_last_wheel_move_right;
};
