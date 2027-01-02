#include "stdafx.h"
#include "PadHandler.h"
#include "Emu/system_config.h"
#include "Emu/Cell/timers.hpp"
#include "Input/pad_thread.h"
#include "Input/product_info.h"

cfg_input g_cfg_input;

PadHandlerBase::PadHandlerBase(pad_handler type) : m_type(type)
{
}

std::vector<std::set<u32>> PadHandlerBase::find_key_combos(const std::unordered_map<u32, std::string>& map, std::string_view cfg_string)
{
	std::vector<std::set<u32>> key_codes;

	const std::vector<pad::combo> combos = cfg_pad::get_combos(cfg_string);

	for (const pad::combo& combo : combos)
	{
		std::set<u32> keys = find_key_codes(map, combo);

		if (!keys.empty())
		{
			key_codes.push_back(std::move(keys));
		}
	}

	return key_codes;
}

std::set<u32> PadHandlerBase::find_key_codes(const std::unordered_map<u32, std::string>& map, const pad::combo& combo)
{
	std::set<u32> key_codes;

	for (const std::string& button_name : combo.buttons())
	{
		for (const auto& [code, name] : map)
		{
			if (button_name == name)
			{
				key_codes.insert(code);
				break;
			}
		}
	}

	return key_codes;
}

s32 PadHandlerBase::MultipliedInput(s32 raw_value, s32 multiplier)
{
	return (multiplier * raw_value) / 100;
}

f32 PadHandlerBase::ScaledInput(f32 raw_value, f32 minimum, f32 maximum, f32 deadzone, f32 range)
{
	if (deadzone > 0 && deadzone > minimum)
	{
		// adjust minimum so we smoothly start at 0 when we surpass the deadzone value
		minimum = deadzone;
	}

	// convert [min, max] to [0, 1]
	const f32 val = static_cast<f32>(std::max(minimum, std::min(raw_value, maximum)) - minimum) / (maximum - minimum);

	// convert [0, 1] to [0, range]
	return range * val;
}

f32 PadHandlerBase::ScaledAxisInput(f32 raw_value, f32 minimum, f32 maximum, f32 deadzone, f32 range)
{
	// convert [min, max] to [0, 1]
	f32 val = static_cast<f32>(std::max(minimum, std::min(raw_value, maximum)) - minimum) / (maximum - minimum);

	if (deadzone > 0)
	{
		// convert [0, 1] to [-0.5, 0.5]
		val -= 0.5f;

		// Convert deadzone to [0, 0.5]
		deadzone = std::max(0.0f, std::min(1.0f, deadzone / maximum)) / 2.0f;

		if (val >= 0.0f)
		{
			// Apply deadzone. The result will be [0, 0.5]
			val = ScaledInput(val, 0.0f, 0.5f, deadzone, 0.5f);
		}
		else
		{
			// Apply deadzone. The result will be [-0.5, 0]
			val = ScaledInput(std::abs(val), 0, 0.5f, deadzone, 0.5f) * -1.0f;
		}

		// convert [-0.5, 0.5] back to [0, 1]
		val += 0.5f;
	}

	// convert [0, 1] to [-range, range]
	return (2.0f * range * val) - range;
}

u16 PadHandlerBase::NormalizeTriggerInput(u16 value, u32 threshold) const
{
	if (value <= threshold || threshold >= trigger_max)
	{
		return static_cast<u16>(0);
	}

	return static_cast<u16>(ScaledInput(static_cast<f32>(value), static_cast<f32>(trigger_min), static_cast<f32>(trigger_max), static_cast<f32>(threshold)));
}

u16 PadHandlerBase::NormalizeDirectedInput(s32 raw_value, s32 threshold, s32 maximum) const
{
	if (threshold >= maximum || maximum <= 0 || raw_value < 0)
	{
		return static_cast<u16>(0);
	}

	return static_cast<u16>(ScaledInput(static_cast<f32>(raw_value), 0.0f, static_cast<f32>(maximum), static_cast<f32>(threshold)));
}

u16 PadHandlerBase::NormalizeStickInput(u16 raw_value, s32 threshold, s32 multiplier, bool ignore_threshold) const
{
	const s32 scaled_value = MultipliedInput(raw_value, multiplier);

	if (ignore_threshold)
	{
		threshold = 0;
	}

	return static_cast<u16>(ScaledInput(static_cast<f32>(scaled_value), 0.0f, static_cast<f32>(thumb_max), static_cast<f32>(threshold)));
}

std::tuple<u16, u16> PadHandlerBase::NormalizeStickDeadzone(s32 inX, s32 inY, u32 deadzone, u32 anti_deadzone) const
{
	f32 X = inX / 255.0f;
	f32 Y = inY / 255.0f;

	const f32 mag = std::min(sqrtf(X * X + Y * Y), 1.f);

	if (mag > 0.f)
	{
		const f32 dz_max = static_cast<f32>(thumb_max);
		const f32 dz = deadzone / dz_max;
		const f32 anti_dz = anti_deadzone / dz_max;

		f32 pos;

		if (dz <= 0.f || mag > dz)
		{
			const f32 range = 1.f - dz;
			pos = std::lerp(anti_dz, 1.f, (mag - dz) / range);
		}
		else
		{
			pos = std::lerp(0.f, anti_dz, mag / dz);
		}

		const f32 scale = pos / mag;
		X *= scale;
		Y *= scale;
	}

	return std::tuple<u16, u16>(ConvertAxis(X), ConvertAxis(Y));
}

u16 PadHandlerBase::Clamp0To255(f32 input)
{
	return static_cast<u16>(std::clamp(input, 0.0f, 255.0f));
}

u16 PadHandlerBase::Clamp0To1023(f32 input)
{
	return static_cast<u16>(std::clamp(input, 0.0f, 1023.0f));
}

u16 PadHandlerBase::ConvertAxis(f32 value)
{
	return static_cast<u16>((value + 1.0) * (255.0 / 2.0));
}

u8 PadHandlerBase::ConvertAngleToU8(f32 angle, f32 distance_to_center)
{
	if (distance_to_center < 0.5f)
		return 0;

	constexpr f32 two_pi = std::numbers::pi_v<f32> * 2;
	angle = -angle;

	if (angle < 0)
		angle += two_pi;

	return static_cast<u8>(std::round(angle / two_pi * 0x100));
}

std::tuple<f32, f32> PadHandlerBase::ConvertToSquirclePoint(u16& inX, u16& inY, u32 squircle_factor)
{
	constexpr f32 radius = 127.5f;

	// convert inX and Y to a (-1, 1) vector;
	const f32 x = (inX - radius) / radius;
	const f32 y = (inY - radius) / radius;

	// compute angle and len of given point to be used for squircle radius. Clamp to circle, we don't want to exceed the squircle.
	const f32 angle = std::atan2(y, x);
	const f32 distance_to_center = std::min(1.0f, std::sqrt(std::pow(x, 2.f) + std::pow(y, 2.f)));

	if (squircle_factor)
	{
		// now find len/point on the given squircle from our current angle and radius in polar coords
		// https://thatsmaths.com/2016/07/14/squircles/
		const f32 new_len = (1 + std::pow(std::sin(2 * angle), 2.f) / (squircle_factor / 1000.f)) * distance_to_center;

		// we now have len and angle, convert to cartesian
		inX = Clamp0To255(std::round(((new_len * std::cos(angle)) + 1) * radius));
		inY = Clamp0To255(std::round(((new_len * std::sin(angle)) + 1) * radius));
	}

	return std::tuple<f32, f32>(angle, distance_to_center);
}

void PadHandlerBase::init_configs()
{
	for (u32 i = 0; i < MAX_GAMEPADS; i++)
	{
		// We need to restore the original defaults first.
		m_pad_configs[i].restore_defaults();

		// Set and apply actual defaults depending on pad handler
		init_config(&m_pad_configs[i]);
	}
}

pad_capabilities PadHandlerBase::get_capabilities(const std::string& /*pad_id*/)
{
	return pad_capabilities
	{
		.has_led = b_has_rgb,
		.has_mono_led = b_has_led,
		.has_player_led = b_has_player_led,
		.has_battery_led = b_has_battery_led,
		.has_rumble = b_has_rumble,
		.has_accel = b_has_motion,
		.has_gyro = b_has_motion,
		.has_pressure_intensity_button = b_has_pressure_intensity_button
	};
}

cfg_pad* PadHandlerBase::get_config(std::string_view pad_id)
{
	int index = 0;

	for (uint i = 0; i < MAX_GAMEPADS; i++)
	{
		if (g_cfg_input.player[i]->handler == m_type)
		{
			if (g_cfg_input.player[i]->device.to_string() == pad_id)
			{
				m_pad_configs[index].from_string(g_cfg_input.player[i]->config.to_string());
				return &m_pad_configs[index];
			}
			index++;
		}
	}

	return nullptr;
}

PadHandlerBase::connection PadHandlerBase::get_next_button_press(const std::string& pad_id, const pad_callback& callback, const pad_fail_callback& fail_callback, gui_call_type call_type, const std::vector<std::string>& buttons, const cfg_pad* emulation_cfg)
{
	if (call_type == gui_call_type::blacklist)
		blacklist.clear();

	if (call_type == gui_call_type::reset_input || call_type == gui_call_type::blacklist)
		min_button_values.clear();

	auto device = get_device(pad_id);

	const connection status = update_connection(device);
	if (status == connection::disconnected)
	{
		if (fail_callback)
			fail_callback(pad_id);
		return status;
	}

	if (status == connection::no_data || call_type == gui_call_type::get_connection)
	{
		return status;
	}

	if (m_type == pad_handler::move)
	{
		// Keep the pad cached to reduce expensive one time requests
		if (!m_pad_for_pad_settings || m_pad_for_pad_settings->m_pad_handler != m_type)
		{
			m_pad_for_pad_settings = std::make_shared<Pad>(m_type, 0, 0, 0, 0);
		}

		// Get extended device ID
		pad_ensemble binding{m_pad_for_pad_settings, device, nullptr};
		get_extended_info(binding);
	}

	// Get the current button values
	auto data = get_button_values(device);

	// Check for each button in our list if its corresponding (maybe remapped) button or axis was pressed.
	// Return the new value if the button was pressed (aka. its value was bigger than 0 or the defined threshold)
	// Get all the legally pressed buttons. We only accept one value per stick though, otherwise it will get messy.
	std::map<std::string, u16> pressed_buttons;
	std::array<std::pair<std::string, u16>, 2> pressed_sticks{};

	for (const auto& [keycode, name] : button_list)
	{
		if (call_type != gui_call_type::blacklist && blacklist.contains(keycode))
			continue;

		const u16 value = data[keycode];
		u16& min_value = min_button_values[keycode];

		if (call_type == gui_call_type::reset_input || value < min_value)
		{
			min_value = value;
			continue;
		}

		const bool is_trigger = get_is_left_trigger(device, keycode) || get_is_right_trigger(device, keycode);
		const bool is_left_stick = !is_trigger && get_is_left_stick(device, keycode);
		const bool is_right_stick = !is_trigger && !is_left_stick && get_is_right_stick(device, keycode);
		const bool is_stick = is_left_stick || is_right_stick;
		const bool is_touch_motion = !is_trigger && !is_stick && get_is_touch_pad_motion(device, keycode);
		const bool is_button = !is_trigger && !is_stick && !is_touch_motion;

		if ((is_trigger && (value > m_trigger_threshold)) ||
			(is_stick && (value > m_thumb_threshold)) ||
			(is_button && (value > button_press_threshold)) ||
			(is_touch_motion && (value > touch_threshold)))
		{
			if (call_type == gui_call_type::blacklist)
			{
				blacklist.insert(keycode);
				input_log.error("%s Calibration: Added key [ %d = %s ] to blacklist. Value = %d", m_type, keycode, name, value);
				continue;
			}

			const u16 diff = value > min_value ? value - min_value : 0;

			if (diff > button_press_threshold)
			{
				if (is_left_stick)
				{
					if (pressed_sticks[0].second < value)
					{
						pressed_sticks[0] = { name, value };
					}
				}
				else if (is_right_stick)
				{
					if (pressed_sticks[1].second < value)
					{
						pressed_sticks[1] = { name, value };
					}
				}
				else
				{
					u16& pressed_value = pressed_buttons[name];
					pressed_value = std::max(pressed_value, value);
				}
			}
		}
	}

	if (call_type == gui_call_type::reset_input)
	{
		return connection::no_data;
	}

	if (call_type == gui_call_type::blacklist)
	{
		if (blacklist.empty())
			input_log.success("%s Calibration: Blacklist is clear. No input spam detected", m_type);
		return status;
	}

	if (callback)
	{
		pad_preview_values preview_values = get_preview_values(data, buttons);
		pad_capabilities capabilities = get_capabilities(pad_id);
		const u32 battery_level = get_battery_level(pad_id);
		pad_emulated_values emulated_values = emulation_cfg ? get_emulated_values(device, *emulation_cfg) : pad_emulated_values{};

		callback(std::move(pressed_buttons), std::move(pressed_sticks), pad_id, battery_level, std::move(preview_values), std::move(capabilities), std::move(emulated_values));
	}

	return status;
}

void PadHandlerBase::get_motion_sensors(const std::string& pad_id, const motion_callback& callback, const motion_fail_callback& fail_callback, motion_preview_values preview_values, const std::array<AnalogSensor, 4>& /*sensors*/)
{
	if (!b_has_motion)
	{
		return;
	}

	// Reset sensors
	auto device = get_device(pad_id);

	const connection status = update_connection(device);
	if (status == connection::disconnected)
	{
		if (fail_callback)
			fail_callback(pad_id, std::move(preview_values));
		return;
	}

	if (status == connection::no_data || !callback)
	{
		return;
	}

	// Keep the pad cached to reduce expensive one time requests
	if (!m_pad_for_pad_settings || m_pad_for_pad_settings->m_pad_handler != m_type)
	{
		m_pad_for_pad_settings = std::make_shared<Pad>(m_type, 0, 0, 0, 0);
	}

	// Get the current motion values
	pad_ensemble binding{m_pad_for_pad_settings, device, nullptr};
	get_extended_info(binding);

	for (usz i = 0; i < preview_values.size(); i++)
	{
		preview_values[i] = m_pad_for_pad_settings->m_sensors[i].m_value;
	}

	callback(pad_id, std::move(preview_values));
}

void PadHandlerBase::convert_stick_values(u16& x_out, u16& y_out, s32 x_in, s32 y_in, u32 deadzone, u32 anti_deadzone, u32 padsquircling, f32& angle, f32& distance_to_center) const
{
	// Normalize our stick axis based on the deadzone
	std::tie(x_out, y_out) = NormalizeStickDeadzone(x_in, y_in, deadzone, anti_deadzone);

	// Apply pad squircling if necessary
	std::tie(angle, distance_to_center) = ConvertToSquirclePoint(x_out, y_out, padsquircling);
}

// Update the pad button values based on their type and thresholds. With this you can use axis or triggers as buttons or vice versa
void PadHandlerBase::TranslateButtonPress(const std::shared_ptr<PadDevice>& device, u32 keyCode, bool& pressed, u16& val, bool use_stick_multipliers, bool ignore_stick_threshold, bool ignore_trigger_threshold)
{
	if (!device || !device->config)
	{
		return;
	}

	if (get_is_left_trigger(device, keyCode))
	{
		pressed = val > (ignore_trigger_threshold ? 0 : device->config->ltriggerthreshold);
		val = pressed ? NormalizeTriggerInput(val, device->config->ltriggerthreshold) : 0;
	}
	else if (get_is_right_trigger(device, keyCode))
	{
		pressed = val > (ignore_trigger_threshold ? 0 : device->config->rtriggerthreshold);
		val = pressed ? NormalizeTriggerInput(val, device->config->rtriggerthreshold) : 0;
	}
	else if (get_is_left_stick(device, keyCode))
	{
		pressed = val > (ignore_stick_threshold ? 0 : device->config->lstickdeadzone);
		val = pressed ? NormalizeStickInput(val, device->config->lstickdeadzone, use_stick_multipliers ? device->config->lstickmultiplier : 100, ignore_stick_threshold) : 0;
	}
	else if (get_is_right_stick(device, keyCode))
	{
		pressed = val > (ignore_stick_threshold ? 0 : device->config->rstickdeadzone);
		val = pressed ? NormalizeStickInput(val, device->config->rstickdeadzone, use_stick_multipliers ? device->config->rstickmultiplier : 100, ignore_stick_threshold) : 0;
	}
	else // normal button (should in theory also support sensitive buttons)
	{
		pressed = val > 0;
		val = pressed ? val : 0;
	}
}

bool PadHandlerBase::bindPadToDevice(std::shared_ptr<Pad> pad)
{
	if (!pad || pad->m_player_id >= g_cfg_input.player.size())
	{
		return false;
	}

	const cfg_player* player_config = g_cfg_input.player[pad->m_player_id];
	if (!player_config)
	{
		return false;
	}

	std::shared_ptr<PadDevice> pad_device = get_device(player_config->device);
	if (!pad_device)
	{
		input_log.error("PadHandlerBase::bindPadToDevice: no PadDevice found for device '%s'", player_config->device.to_string());
		return false;
	}

	m_pad_configs[pad->m_player_id].from_string(player_config->config.to_string());
	pad_device->config = &m_pad_configs[pad->m_player_id];
	pad_device->player_id = pad->m_player_id;
	cfg_pad* config = pad_device->config;
	if (config == nullptr)
	{
		input_log.error("PadHandlerBase::bindPadToDevice: no profile found for device %d '%s'", m_bindings.size(), player_config->device.to_string());
		return false;
	}

	std::array<std::vector<std::set<u32>>, button::button_count> mapping = get_mapped_key_codes(pad_device, config);

	u32 pclass_profile = 0x0;
	u32 capabilities = CELL_PAD_CAPABILITY_PS3_CONFORMITY | CELL_PAD_CAPABILITY_PRESS_MODE | CELL_PAD_CAPABILITY_HP_ANALOG_STICK | CELL_PAD_CAPABILITY_ACTUATOR | CELL_PAD_CAPABILITY_SENSOR_MODE;

	for (const input::product_info& product : input::get_products_by_class(config->device_class_type))
	{
		if (product.vendor_id == config->vendor_id && product.product_id == config->product_id)
		{
			pclass_profile = product.pclass_profile;
			capabilities = product.capabilites;
		}
	}

	pad->Init
	(
		CELL_PAD_STATUS_DISCONNECTED,
		capabilities,
		CELL_PAD_DEV_TYPE_STANDARD,
		config->device_class_type,
		pclass_profile,
		config->vendor_id,
		config->product_id,
		config->pressure_intensity
	);

	init_pad_buttons(*pad, mapping);

	pad->m_sensors[0] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_X, 0, 0, 0, DEFAULT_MOTION_X);
	pad->m_sensors[1] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_Y, 0, 0, 0, DEFAULT_MOTION_Y);
	pad->m_sensors[2] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_Z, 0, 0, 0, DEFAULT_MOTION_Z);
	pad->m_sensors[3] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_G, 0, 0, 0, DEFAULT_MOTION_G);

	pad->m_vibrate_motors[0] = VibrateMotor(true);
	pad->m_vibrate_motors[1] = VibrateMotor(false);

	m_bindings.emplace_back(pad, pad_device, nullptr);

	return true;
}

std::array<std::vector<std::set<u32>>, PadHandlerBase::button::button_count> PadHandlerBase::get_mapped_key_codes(const std::shared_ptr<PadDevice>& device, const cfg_pad* cfg)
{
	std::array<std::vector<std::set<u32>>, button::button_count> mapping{};
	if (!device || !cfg)
		return mapping;

	mapping[button::up]       = find_key_combos(button_list, cfg->up.to_string());
	mapping[button::down]     = find_key_combos(button_list, cfg->down.to_string());
	mapping[button::left]     = find_key_combos(button_list, cfg->left.to_string());
	mapping[button::right]    = find_key_combos(button_list, cfg->right.to_string());
	mapping[button::cross]    = find_key_combos(button_list, cfg->cross.to_string());
	mapping[button::square]   = find_key_combos(button_list, cfg->square.to_string());
	mapping[button::circle]   = find_key_combos(button_list, cfg->circle.to_string());
	mapping[button::triangle] = find_key_combos(button_list, cfg->triangle.to_string());
	mapping[button::start]    = find_key_combos(button_list, cfg->start.to_string());
	mapping[button::select]   = find_key_combos(button_list, cfg->select.to_string());
	mapping[button::l1]       = find_key_combos(button_list, cfg->l1.to_string());
	mapping[button::l2]       = find_key_combos(button_list, cfg->l2.to_string());
	mapping[button::l3]       = find_key_combos(button_list, cfg->l3.to_string());
	mapping[button::r1]       = find_key_combos(button_list, cfg->r1.to_string());
	mapping[button::r2]       = find_key_combos(button_list, cfg->r2.to_string());
	mapping[button::r3]       = find_key_combos(button_list, cfg->r3.to_string());
	mapping[button::ls_left]  = find_key_combos(button_list, cfg->ls_left.to_string());
	mapping[button::ls_right] = find_key_combos(button_list, cfg->ls_right.to_string());
	mapping[button::ls_down]  = find_key_combos(button_list, cfg->ls_down.to_string());
	mapping[button::ls_up]    = find_key_combos(button_list, cfg->ls_up.to_string());
	mapping[button::rs_left]  = find_key_combos(button_list, cfg->rs_left.to_string());
	mapping[button::rs_right] = find_key_combos(button_list, cfg->rs_right.to_string());
	mapping[button::rs_down]  = find_key_combos(button_list, cfg->rs_down.to_string());
	mapping[button::rs_up]    = find_key_combos(button_list, cfg->rs_up.to_string());
	mapping[button::ps]       = find_key_combos(button_list, cfg->ps.to_string());

	mapping[button::skateboard_ir_nose]    = find_key_combos(button_list, cfg->ir_nose.to_string());
	mapping[button::skateboard_ir_tail]    = find_key_combos(button_list, cfg->ir_tail.to_string());
	mapping[button::skateboard_ir_left]    = find_key_combos(button_list, cfg->ir_left.to_string());
	mapping[button::skateboard_ir_right]   = find_key_combos(button_list, cfg->ir_right.to_string());
	mapping[button::skateboard_tilt_left]  = find_key_combos(button_list, cfg->tilt_left.to_string());
	mapping[button::skateboard_tilt_right] = find_key_combos(button_list, cfg->tilt_right.to_string());

	if (b_has_pressure_intensity_button)
	{
		mapping[button::pressure_intensity_button] = find_key_combos(button_list, cfg->pressure_intensity_button.to_string());
	}

	if (b_has_analog_limiter_button)
	{
		mapping[button::analog_limiter_button] = find_key_combos(button_list, cfg->analog_limiter_button.to_string());
	}

	if (b_has_orientation)
	{
		mapping[button::orientation_reset_button] = find_key_combos(button_list, cfg->orientation_reset_button.to_string());
	}

	return mapping;
}

void PadHandlerBase::init_pad_buttons(Pad& pad, const std::array<std::vector<std::set<u32>>, button::button_count>& mapping) const
{
	pad.m_buttons.clear();
	pad.m_pressure_intensity_button_index = -1;
	pad.m_analog_limiter_button_index = -1;
	pad.m_orientation_reset_button_index = -1;

	if (b_has_pressure_intensity_button)
	{
		pad.m_buttons.emplace_back(special_button_offset, mapping[button::pressure_intensity_button], special_button_value::pressure_intensity);
		pad.m_pressure_intensity_button_index = static_cast<s32>(pad.m_buttons.size()) - 1;
	}

	if (b_has_analog_limiter_button)
	{
		pad.m_buttons.emplace_back(special_button_offset, mapping[button::analog_limiter_button], special_button_value::analog_limiter);
		pad.m_analog_limiter_button_index = static_cast<s32>(pad.m_buttons.size()) - 1;
	}

	if (b_has_orientation)
	{
		pad.m_buttons.emplace_back(special_button_offset, mapping[button::orientation_reset_button], special_button_value::orientation_reset);
		pad.m_orientation_reset_button_index = static_cast<s32>(pad.m_buttons.size()) - 1;
	}

	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::up], CELL_PAD_CTRL_UP);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::down], CELL_PAD_CTRL_DOWN);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::left], CELL_PAD_CTRL_LEFT);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::right], CELL_PAD_CTRL_RIGHT);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::cross], CELL_PAD_CTRL_CROSS);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::square], CELL_PAD_CTRL_SQUARE);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::circle], CELL_PAD_CTRL_CIRCLE);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::triangle], CELL_PAD_CTRL_TRIANGLE);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::l1], CELL_PAD_CTRL_L1);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::l2], CELL_PAD_CTRL_L2);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::l3], CELL_PAD_CTRL_L3);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::r1], CELL_PAD_CTRL_R1);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, mapping[button::r2], CELL_PAD_CTRL_R2);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::r3], CELL_PAD_CTRL_R3);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::start], CELL_PAD_CTRL_START);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::select], CELL_PAD_CTRL_SELECT);
	pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, mapping[button::ps], CELL_PAD_CTRL_PS);

	if (pad.m_class_type == CELL_PAD_PCLASS_TYPE_SKATEBOARD)
	{
		pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_PRESS_PIGGYBACK, mapping[button::skateboard_ir_nose], CELL_PAD_CTRL_PRESS_TRIANGLE);
		pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_PRESS_PIGGYBACK, mapping[button::skateboard_ir_tail], CELL_PAD_CTRL_PRESS_CIRCLE);
		pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_PRESS_PIGGYBACK, mapping[button::skateboard_ir_left], CELL_PAD_CTRL_PRESS_CROSS);
		pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_PRESS_PIGGYBACK, mapping[button::skateboard_ir_right], CELL_PAD_CTRL_PRESS_SQUARE);
		pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_PRESS_PIGGYBACK, mapping[button::skateboard_tilt_left], CELL_PAD_CTRL_PRESS_L1);
		pad.m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_PRESS_PIGGYBACK, mapping[button::skateboard_tilt_right], CELL_PAD_CTRL_PRESS_R1);
	}

	const auto set_stick = [&pad](usz index, u32 offset, const std::vector<std::set<u32>>& key_combos_min, const std::vector<std::set<u32>>& key_combos_max)
	{
		AnalogStick& stick = pad.m_sticks[index];
		stick.m_offset = offset;
		stick.m_key_combos_min = key_combos_min;
		stick.m_key_combos_max = key_combos_max;
	};

	set_stick(0, CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X, mapping[button::ls_left], mapping[button::ls_right]);
	set_stick(1, CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y, mapping[button::ls_down], mapping[button::ls_up]);
	set_stick(2, CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X, mapping[button::rs_left], mapping[button::rs_right]);
	set_stick(3, CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_Y, mapping[button::rs_down], mapping[button::rs_up]);
}

pad_emulated_values PadHandlerBase::get_emulated_values(const std::shared_ptr<PadDevice>& device, const cfg_pad& cfg)
{
	if (!device)
	{
		return {};
	}

	if (!m_pad_for_pad_settings || m_pad_for_pad_settings->m_pad_handler != m_type)
	{
		m_pad_for_pad_settings = std::make_shared<Pad>(m_type, 0, 0, 0, 0);
	}

	Pad& pad = *m_pad_for_pad_settings;
	pad.m_class_type = cfg.device_class_type.get();
	pad.m_pressure_intensity = static_cast<u8>((255 * cfg.pressure_intensity.get()) / 100);

	init_pad_buttons(pad, get_mapped_key_codes(device, &cfg));

	cfg_pad* device_config = device->config;
	device->config = const_cast<cfg_pad*>(&cfg);
	PadHandlerBase::get_mapping(pad_ensemble(m_pad_for_pad_settings, device, nullptr));
	device->config = device_config;

	return make_emulated_values(pad);
}

pad_emulated_values PadHandlerBase::make_emulated_values(const Pad& pad)
{
	pad_emulated_values values{};

	for (const Button& button : pad.m_buttons)
	{
		if (button.m_offset == CELL_PAD_BTN_OFFSET_DIGITAL1 || button.m_offset == CELL_PAD_BTN_OFFSET_DIGITAL2)
		{
			values.buttons.push_back(pad_emulated_values::button
			{
				.offset = button.m_offset,
				.key_code = button.m_outKeyCode,
				.value = button.m_value,
				.pressed = button.m_pressed
			});
		}
	}

	for (usz i = 0; i < values.sticks.size(); i++)
	{
		values.sticks[i] = pad.m_sticks[i].m_value;
	}

	values.valid = true;
	return values;
}

void PadHandlerBase::get_mapping(const pad_ensemble& binding)
{
	const auto& device = binding.device;
	const auto& pad = binding.pad;

	if (!device || !pad)
		return;

	const cfg_pad* cfg = device->config;
	if (!cfg)
		return;

	auto button_values = get_button_values(device);

	// Find out if special buttons are pressed (introduced by RPCS3).
	// These buttons will have a delay of one cycle, but whatever.
	const bool analog_limiter_enabled = pad->get_analog_limiter_button_active(cfg->analog_limiter_toggle_mode.get(), pad->m_player_id);
	const bool adjust_pressure = pad->get_pressure_intensity_button_active(cfg->pressure_intensity_toggle_mode.get(), pad->m_player_id);
	const u32 pressure_intensity_deadzone = cfg->pressure_intensity_deadzone.get();

	// Translate any corresponding keycodes to our normal DS3 buttons and triggers
	for (Button& button : pad->m_buttons)
	{
		bool pressed{};
		u16 value{};

		// The DS3 Button is considered pressed if any configured button combination is pressed
		for (const std::set<u32>& combo : button.m_key_combos)
		{
			bool combo_pressed = !combo.empty();
			u16 combo_val = 0;

			// The button combination is only considered pressed if all the buttons are pressed
			for (u32 code : combo)
			{
				bool btn_pressed{};
				u16 btn_val = button_values[code];
				TranslateButtonPress(device, code, btn_pressed, btn_val, analog_limiter_enabled);

				if (btn_pressed == false)
				{
					combo_pressed = false;
					break;
				}

				// Modify pressure if necessary if the button was pressed
				if (adjust_pressure)
				{
					btn_val = pad->m_pressure_intensity;
				}
				else if (pressure_intensity_deadzone > 0)
				{
					// Ignore triggers, since they have their own deadzones
					if (!get_is_left_trigger(device, code) && !get_is_right_trigger(device, code))
					{
						btn_val = NormalizeDirectedInput(btn_val, pressure_intensity_deadzone, 255);
					}
				}

				// Take minimum combo value. Otherwise we will always end up with the max value in case an actual button is part of the combo.
				combo_val = (combo_val == 0) ? btn_val : std::min(combo_val, btn_val);
			}

			if (combo_pressed)
			{
				value = std::max(value, combo_val);
				pressed = value > 0;
			}
		}

		button.m_value = value;
		button.m_pressed = pressed;
	}

	// used to get the absolute value of an axis
	s32 stick_val[4]{};

	// Translate any corresponding keycodes to our two sticks. (ignoring thresholds for now)
	for (usz i = 0; i < pad->m_sticks.size(); i++)
	{
		bool pressed{};
		u16 val_min{};
		u16 val_max{};

		// The DS3 Stick direction is considered pressed if any configured button combination is pressed
		const auto get_stick_val = [this, &device, &button_values, &pressed, analog_limiter_enabled](const std::vector<std::set<u32>>& combos, u16& value)
		{
			for (const std::set<u32>& combo : combos)
			{
				bool combo_pressed = !combo.empty();
				u16 combo_val = 0;

				for (u32 key_min : combo)
				{
					bool btn_pressed{};
					u16 btn_val = button_values[key_min];

					TranslateButtonPress(device, key_min, btn_pressed, btn_val, analog_limiter_enabled, true);

					if (btn_pressed == false)
					{
						combo_pressed = false;
						break;
					}

					// Take minimum combo value. Otherwise we will always end up with the max value in case an actual button is part of the combo.
					combo_val = (combo_val == 0) ? btn_val : std::min(combo_val, btn_val);
				}

				if (combo_pressed)
				{
					value = std::max(value, combo_val);
					pressed = value > 0;
				}
			}
		};

		// m_key_combos_min are the mapped keys for left or down
		get_stick_val(pad->m_sticks[i].m_key_combos_min, val_min);

		// m_key_combos_max are the mapped keys for right or up
		get_stick_val(pad->m_sticks[i].m_key_combos_max, val_max);

		// cancel out opposing values and get the resulting difference
		stick_val[i] = val_max - val_min;
	}

	u16 lx, ly, rx, ry;
	f32 l_angle, l_distance_to_center, r_angle, r_distance_to_center;

	// Normalize and apply pad squircling
	convert_stick_values(lx, ly, stick_val[0], stick_val[1], cfg->lstickdeadzone, cfg->lstick_anti_deadzone, cfg->lpadsquircling, l_angle, l_distance_to_center);
	convert_stick_values(rx, ry, stick_val[2], stick_val[3], cfg->rstickdeadzone, cfg->rstick_anti_deadzone, cfg->rpadsquircling, r_angle, r_distance_to_center);

	if (m_type == pad_handler::ds4)
	{
		ly = 255 - ly;
		ry = 255 - ry;

		// these are added with previous value and divided to 'smooth' out the readings
		// the ds4 seems to rapidly flicker sometimes between two values and this seems to stop that

		pad->m_sticks[0].m_value = (lx + pad->m_sticks[0].m_value) / 2; // LX
		pad->m_sticks[1].m_value = (ly + pad->m_sticks[1].m_value) / 2; // LY
		pad->m_sticks[2].m_value = (rx + pad->m_sticks[2].m_value) / 2; // RX
		pad->m_sticks[3].m_value = (ry + pad->m_sticks[3].m_value) / 2; // RY
	}
	else
	{
		pad->m_sticks[0].m_value = lx;
		pad->m_sticks[1].m_value = 255 - ly;
		pad->m_sticks[2].m_value = rx;
		pad->m_sticks[3].m_value = 255 - ry;
	}

	pad->m_angles[0] = ConvertAngleToU8(l_angle, l_distance_to_center);
	pad->m_angles[1] = ConvertAngleToU8(r_angle, r_distance_to_center);
}

void PadHandlerBase::process()
{
	for (usz i = 0; i < m_bindings.size(); ++i)
	{
		auto& device = m_bindings[i].device;
		auto& pad    = m_bindings[i].pad;

		if (!device || !pad)
			continue;

		pad->move_data.orientation_enabled = b_has_orientation && device->config && device->config->orientation_enabled.get();

		// Disable pad vibration if no new data was sent for 3 seconds
		if (pad->m_last_rumble_time_us > 0)
		{
			std::lock_guard lock(pad::g_pad_mutex);

			if ((get_system_time() - pad->m_last_rumble_time_us) > 3'000'000)
			{
				for (VibrateMotor& motor : pad->m_vibrate_motors)
				{
					motor.value = 0;
					motor.adjusted_value = 0;
				}

				pad->m_last_rumble_time_us = 0;
			}
		}

		const connection status = update_connection(device);

		switch (status)
		{
		case connection::no_data:
		case connection::connected:
		{
			if (!last_connection_status[i])
			{
				input_log.success("%s device %d connected", m_type, i);

				pad->m_port_status |= CELL_PAD_STATUS_CONNECTED + CELL_PAD_STATUS_ASSIGN_CHANGES;

				last_connection_status[i] = true;
				connected_devices++;

				if (b_has_orientation)
				{
					device->reset_orientation();
				}
			}

			if (status == connection::no_data)
			{
				// TODO: don't skip entirely if buddy device has data
				apply_pad_data(m_bindings[i]);
				continue;
			}

			break;
		}
		case connection::disconnected:
		{
			if (g_cfg.io.keep_pads_connected)
			{
				if (!last_connection_status[i])
				{
					input_log.success("%s device %d connected by force", m_type, i);

					pad->m_port_status |= CELL_PAD_STATUS_CONNECTED + CELL_PAD_STATUS_ASSIGN_CHANGES;

					last_connection_status[i] = true;
					connected_devices++;
				}
				continue;
			}

			if (last_connection_status[i])
			{
				input_log.error("%s device %d disconnected", m_type, i);

				pad->m_port_status &= ~CELL_PAD_STATUS_CONNECTED;
				pad->m_port_status |= CELL_PAD_STATUS_ASSIGN_CHANGES;

				last_connection_status[i] = false;
				connected_devices--;

				if (b_has_orientation)
				{
					device->reset_orientation();
				}
			}
			continue;
		}
		}

		get_mapping(m_bindings[i]);
		get_extended_info(m_bindings[i]);
		get_orientation(m_bindings[i]);
		apply_pad_data(m_bindings[i]);
	}
}

void PadHandlerBase::set_raw_orientation(ps_move_data& move_data, f32 accel_x, f32 accel_y, f32 accel_z, f32 gyro_x, f32 gyro_y, f32 gyro_z)
{
	if (!move_data.orientation_enabled)
	{
		move_data.reset_sensors();
		return;
	}

	// This function expects DS3 sensor accel values in linear velocity (m/s²) and gyro values in angular velocity (degree/s)
	// The default position is flat on the ground, pointing forward.
	// The accelerometers constantly measure G forces.
	// The gyros measure changes in orientation and will reset when the device isn't moved anymore.
	move_data.accelerometer.x() = -accel_x;      // move_data: Increases if the device is rolled to the left
	move_data.accelerometer.y() = accel_z;       // move_data: Increases if the device is pitched upwards
	move_data.accelerometer.z() = accel_y;       // move_data: Increases if the device is moved upwards
	move_data.gyro.x() = degree_to_rad(-gyro_x); // move_data: Increases if the device is pitched upwards
	move_data.gyro.y() = degree_to_rad(gyro_z);  // move_data: Increases if the device is rolled to the right
	move_data.gyro.z() = degree_to_rad(-gyro_y); // move_data: Increases if the device is yawed to the left
}

void PadHandlerBase::set_raw_orientation(Pad& pad)
{
	if (!pad.move_data.orientation_enabled)
	{
		pad.move_data.reset_sensors();
		return;
	}

	// acceleration (linear velocity in m/s²)
	const f32 accel_x = (pad.m_sensors[0].m_value - 512) / static_cast<f32>(MOTION_ONE_G);
	const f32 accel_y = (pad.m_sensors[1].m_value - 512) / static_cast<f32>(MOTION_ONE_G);
	const f32 accel_z = (pad.m_sensors[2].m_value - 512) / static_cast<f32>(MOTION_ONE_G);

	// gyro (angular velocity in degree/s)
	constexpr f32 gyro_x = 0.0f;
	const f32 gyro_y = (pad.m_sensors[3].m_value - 512) / (123.f / 90.f);
	constexpr f32 gyro_z = 0.0f;

	set_raw_orientation(pad.move_data, accel_x, accel_y, accel_z, gyro_x, gyro_y, gyro_z);
}

void PadHandlerBase::get_orientation(const pad_ensemble& binding) const
{
	if (!b_has_orientation) return;

	const auto& pad = binding.pad;
	const auto& device = binding.device;
	if (!pad || !device) return;

	if (pad->move_data.calibration_requested)
	{
		device->reset_orientation();
		pad->move_data.quaternion = ps_move_data::default_quaternion;
		pad->move_data.calibration_succeeded = true;
		return;
	}

	// The game told us that the controller currently points at the camera (see cellGemSetYaw)
	if (std::exchange(pad->move_data.orientation_reset_requested, false))
	{
		device->reset_orientation();
		pad->move_data.quaternion = ps_move_data::default_quaternion;
		return;
	}

	if (!pad->move_data.orientation_enabled || pad->get_orientation_reset_button_active())
	{
		// This can be called extensively in quick succession, so let's just reset the pointer instead of creating a new object.
		device->ahrs.reset();
		pad->move_data.quaternion = ps_move_data::default_quaternion;
		return;
	}

	device->update_orientation(pad->move_data);
}

static void set_fusion_settings(FusionAhrs* ahrs, f32 sample_rate, bool drift_correction)
{
	FusionAhrsSettings settings = fusionAhrsDefaultSettings;
	settings.sampleRate = sample_rate;
	settings.convention = FusionConvention::FusionConventionEnu;

	if (drift_correction)
	{
		// Continuously pull the inclination towards the gravity measured by the accelerometer.
		// The accelerometer is ignored while the device is accelerated (e.g. swung), unless that lasts longer than the rejection timeout.
		settings.gain = 0.5f;
		settings.accelerationRejection = 10.0f; // degrees
		settings.magneticRejection = 10.0f;     // degrees
		settings.rejectionTimeout = 5.0f;       // seconds
	}
	else
	{
		// Only use the accelerometer during the startup period. Afterwards we only integrate the gyro.
		settings.gain = 0.0f;
	}

	FusionAhrsSetSettings(ahrs, &settings);
}

void PadDevice::reset_orientation()
{
	// Initialize Fusion
	ahrs = std::make_shared<FusionAhrs>();
	FusionAhrsInitialise(ahrs.get());

	ahrs_sample_rate = fusionAhrsDefaultSettings.sampleRate;
	ahrs_measured_sample_rate = 0.0f;
	set_fusion_settings(ahrs.get(), ahrs_sample_rate, ahrs_drift_correction);

	// Start measuring the sample period from scratch and discard samples from before the reset
	last_ahrs_update_time_us = 0;
	imu_sample_count = 0;
}

void PadDevice::update_orientation(ps_move_data& move_data)
{
	if (!ahrs)
	{
		reset_orientation();
	}

	if (!queues_imu_samples)
	{
		// Use the current sensor values and the elapsed time since the last update
		const u64 now_us = get_system_time();
		const f32 elapsed_sec = (last_ahrs_update_time_us == 0) ? 0.0f : ((now_us - last_ahrs_update_time_us) / 1'000'000.0f);
		last_ahrs_update_time_us = now_us;

		// We need a valid sample period. Skip the first update after a reset.
		if (elapsed_sec > 0.0f)
		{
			imu_samples[0] = { move_data.accelerometer, move_data.gyro };
			imu_sample_count = 1;
			imu_sample_delta_time = elapsed_sec;
		}
	}

	// Feed each queued sample to the AHRS
	const u32 sample_count = std::exchange(imu_sample_count, 0);
	f32 elapsed_sec = 0.0f;

	for (u32 i = 0; i < sample_count; i++)
	{
		if (update_ahrs(move_data, ::at32(imu_samples, i), imu_sample_delta_time))
		{
			elapsed_sec += imu_sample_delta_time;
		}
	}

	if (elapsed_sec > 0.0f)
	{
		move_data.update_orientation(elapsed_sec);
	}
}

bool PadDevice::update_ahrs(ps_move_data& move_data, const imu_sample& sample, f32 elapsed_sec)
{
	if (!ahrs || !(elapsed_sec > 0.0f))
	{
		return false;
	}

	const ps_move_data::vect<3>& accel = sample.accelerometer;
	const ps_move_data::vect<3>& gyro = sample.gyro;

	// The sensor data in move_data uses the following device frame (see set_raw_orientation and the PS Move handler):
	//   x: right, y: forward (towards the sphere), z: up (buttons)
	// The accelerometer and gyro share this frame.
	// Fusion uses East-North-Up, so we can feed it the device frame as is. The identity orientation is then "flat, pointing forward",
	// and the accelerometer measures +1g on the z axis at rest, which is what Fusion expects as gravity reference.
	ensure(ahrs->convention == FusionConvention::FusionConventionEnu); // East-North-Up

	const FusionVector accelerometer{
		.axis {
			.x = accel.x(),
			.y = accel.y(),
			.z = accel.z()
		}
	};

	FusionVector gyroscope{
		.axis {
			.x = PadHandlerBase::rad_to_degree(gyro.x()),
			.y = PadHandlerBase::rad_to_degree(gyro.y()),
			.z = PadHandlerBase::rad_to_degree(gyro.z())
		}
	};

	if (!std::isfinite(gyroscope.axis.x) || !std::isfinite(gyroscope.axis.y) || !std::isfinite(gyroscope.axis.z))
	{
		return false;
	}

	if (ahrs_drift_correction && !gyro_bias_initialized)
	{
		FusionBiasInitialise(&gyro_bias);
		gyro_bias_initialized = true;
	}

	// Keep a backup in case the update yields an invalid orientation (e.g. due to garbage sensor data)
	const FusionAhrs ahrs_backup = *ahrs;
	const FusionBias gyro_bias_backup = gyro_bias;

	// The startup gain ramp and the rejection timeout are calculated per sample, so the settings have to match the actual sample rate.
	// Otherwise the startup period would depend on how often we get here.
	// Applying the settings also resets the internal rejection state, so we only do it if the sample rate changed noticeably.
	const f32 sample_rate = 1.0f / elapsed_sec;
	ahrs_measured_sample_rate = (ahrs_measured_sample_rate > 0.0f) ? (ahrs_measured_sample_rate * 0.9f + sample_rate * 0.1f) : sample_rate;

	if (std::abs(ahrs_measured_sample_rate - ahrs_sample_rate) > ahrs_sample_rate * 0.25f)
	{
		ahrs_sample_rate = ahrs_measured_sample_rate;
		set_fusion_settings(ahrs.get(), ahrs_sample_rate, ahrs_drift_correction);
	}

	// Remove the gyro offset. The offset is learned while the device is stationary.
	// The stationary period and the filter are also calculated per sample, so the settings have to match the sample rate as well.
	if (ahrs_drift_correction)
	{
		if (gyro_bias.settings.sampleRate != ahrs_sample_rate)
		{
			FusionBiasSettings bias_settings = fusionBiasDefaultSettings;
			bias_settings.sampleRate = ahrs_sample_rate;
			bias_settings.stationaryThreshold = 10.0f;
			FusionBiasSetSettings(&gyro_bias, &bias_settings);
		}

		gyroscope = FusionBiasUpdate(&gyro_bias, gyroscope);
	}

	// Update Fusion.
	// We don't use the magnetometer. It would need a proper calibration and would make the heading absolute instead of relative to the calibration pose.
	// Note: FusionAhrsUpdateNoMagnetometer would also lock the heading during the startup period, so we pass a zero vector instead.
	FusionAhrsSetSamplePeriod(ahrs.get(), elapsed_sec);
	FusionAhrsUpdate(ahrs.get(), gyroscope, accelerometer, FusionVector{});

	// Get quaternion
	const FusionQuaternion quaternion = FusionAhrsGetQuaternion(ahrs.get());

	if (!std::isfinite(quaternion.array[0]) || !std::isfinite(quaternion.array[1]) ||
		!std::isfinite(quaternion.array[2]) || !std::isfinite(quaternion.array[3]))
	{
		// Discard this update and keep the last valid orientation
		*ahrs = ahrs_backup;
		gyro_bias = gyro_bias_backup;
		return false;
	}

	// Convert the quaternion from the device frame (x: right, y: forward, z: up) to the cellGem frame (x: right, y: up, z: backward).
	// The cellGem identity orientation is "facing the camera with buttons up", which is the same pose as our "flat, pointing forward".
	// The change of basis is a proper rotation C with (x, y, z) -> (x, z, -y), so q' = C * q * C^-1 = (w, C * v).
	// This is the same transform that ps move api uses for its OpenGL sensor basis.
	move_data.quaternion[0] = quaternion.array[1];  // x =  x
	move_data.quaternion[1] = quaternion.array[3];  // y =  z
	move_data.quaternion[2] = -quaternion.array[2]; // z = -y
	move_data.quaternion[3] = quaternion.array[0];  // w

	return true;
}
