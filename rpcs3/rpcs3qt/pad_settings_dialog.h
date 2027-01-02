#pragma once

#include <QButtonGroup>
#include <QDialog>
#include <QLabel>
#include <QPainterPath>
#include <QPointer>
#include <QTimer>
#include <QComboBox>

#include <array>
#include <map>
#include <mutex>
#include <set>

#include "Emu/Io/PadHandler.h"
#include "Emu/Io/pad_config.h"
#include "Emu/GameInfo.h"
#include "Utilities/Thread.h"
#include "pad_device_info.h"

class gui_settings;
class PadHandlerBase;
class pad_skateboard_settings_dialog;

namespace Ui
{
	class pad_settings_dialog;
}

class pad_settings_dialog : public QDialog
{
	Q_OBJECT

	const int MAX_PLAYERS = 7;

	enum button_ids
	{
		id_pad_begin, // begin

		id_pad_lstick_left,
		id_pad_lstick_down,
		id_pad_lstick_right,
		id_pad_lstick_up,

		id_pad_left,
		id_pad_down,
		id_pad_right,
		id_pad_up,

		id_pad_l1,
		id_pad_l2,
		id_pad_l3,

		id_pad_start,
		id_pad_select,
		id_pad_ps,

		id_pad_r1,
		id_pad_r2,
		id_pad_r3,

		id_pad_square,
		id_pad_cross,
		id_pad_circle,
		id_pad_triangle,

		id_pad_rstick_left,
		id_pad_rstick_down,
		id_pad_rstick_right,
		id_pad_rstick_up,

		id_pressure_intensity, // Special button for pressure intensity
		id_analog_limiter, // Special button for analog limiter
		id_orientation_reset, // Special button for orientation reset

		id_skateboard_ir_nose, // Skateboard infrared nose
		id_skateboard_ir_tail, // Skateboard infrared tail
		id_skateboard_ir_left, // Skateboard infrared left
		id_skateboard_ir_right, // Skateboard infrared right
		id_skateboard_tilt_left, // Skateboard tilt left
		id_skateboard_tilt_right, // Skateboard tilt right

		id_pad_end, // end

		id_led,
		id_reset_parameters,
		id_blacklist,
		id_refresh,
		id_add_config_file,
		id_remove_config_file
	};

	// The buttons of the input preview. The first ten are expected in this order by the pad handlers.
	static constexpr std::array s_preview_buttons =
	{
		id_pad_l2,
		id_pad_r2,
		id_pad_lstick_left,
		id_pad_lstick_right,
		id_pad_lstick_down,
		id_pad_lstick_up,
		id_pad_rstick_left,
		id_pad_rstick_right,
		id_pad_rstick_down,
		id_pad_rstick_up,

		id_pad_left,
		id_pad_down,
		id_pad_right,
		id_pad_up,
		id_pad_l1,
		id_pad_l3,
		id_pad_r1,
		id_pad_r3,
		id_pad_start,
		id_pad_select,
		id_pad_ps,
		id_pad_square,
		id_pad_cross,
		id_pad_circle,
		id_pad_triangle
	};

	enum class binding_mode
	{
		single,
		multi,
		combo
	};

	struct pad_button
	{
		pad_button() {}
		pad_button(cfg::string* cfg_text) : m_cfg_text(ensure(cfg_text))
		{
			update(*cfg_text);
		}

		void insert_button(const std::string& button, binding_mode mode);
		void update(const std::string& button_string);

		cfg::string* cfg_text() const { return m_cfg_text; }
		const std::string& button_string() const { return m_button_string; }
		const QString& text() const { return m_text; }

	private:
		cfg::string* m_cfg_text = nullptr;
		std::string m_button_string;
		QString m_text;
	};

	const QString Disconnected_suffix = tr(" (disconnected)");

public:
	explicit pad_settings_dialog(std::shared_ptr<gui_settings> gui_settings, QWidget* parent = nullptr, const GameInfo* game = nullptr);
	~pad_settings_dialog();

private Q_SLOTS:
	void OnPadButtonClicked(int id);
	void OnTabChanged(int index);
	void RefreshHandlers();
	void ChangeHandler();
	void ChangeConfig(const QString& config_file);
	void ChangeDevice(int index);
	void HandleDeviceClassChange(u32 class_id) const;
	void HandleDeviceProductChange(u32 product_id) const;
	void AddConfigFile();
	void RemoveConfigFile();
	/** Update the current player config with the GUI values. */
	void ApplyCurrentPlayerConfig(int new_player_id);
	void RefreshPads();

private:
	std::unique_ptr<Ui::pad_settings_dialog> ui;
	std::string m_title_id;
	std::shared_ptr<gui_settings> m_gui_settings;

	QObject* m_clear_binding_object = nullptr;

	// Tooltips
	QString m_description;
	QHash<QObject*, QString> m_descriptions;
	QPointer<QWidget> m_description_widget; // The widget that was passed to UpdateDescription the last time
	QTimer m_description_timer;
	int m_description_pause_ticks = 0;
	bool m_description_at_end = false;

	// Capabilities
	bool m_enable_buttons{ false };
	bool m_enable_rumble{ false };
	bool m_enable_deadzones{ false };
	bool m_enable_led{ false };
	bool m_enable_battery{ false };
	bool m_enable_battery_led{ false };
	bool m_enable_motion{ false };
	bool m_enable_pressure_intensity_button{ true };
	bool m_enable_analog_limiter_button{ true };
	bool m_enable_orientation_reset_button{ true };

	// Skateboard settings
	pad_skateboard_settings_dialog* m_skateboard_dialog = nullptr;

	// Button Mapping
	QButtonGroup* m_pad_buttons = nullptr;
	atomic_t<u32> m_button_id = button_ids::id_pad_begin;
	std::map<int /*id*/, pad_button /*info*/> m_cfg_entries;
	std::map<int /*id*/, std::string> m_duplicate_combos;

	// Controller image. The buttons are highlighted while their mapped inputs are pressed
	QPixmap m_controller_pixmap;
	std::set<u32> m_highlighted_buttons;

	// Pressed keys and mouse buttons (keyboard handler only)
	std::map<std::pair<u32, int> /*native scan code, key*/, std::string /*name*/> m_pressed_keys;
	Qt::MouseButtons m_pressed_mouse_buttons = Qt::NoButton;

	// Real time stick values
	int m_lx = 0;
	int m_ly = 0;
	int m_rx = 0;
	int m_ry = 0;

	// Real time trigger values
	int m_trigger_left = 0;
	int m_trigger_right = 0;

	// Rumble
	static constexpr u8 m_min_force = 0;
	static constexpr u8 m_max_force = 255;

	// Backup for standard button palette
	QPalette m_palette;

	// Pad Handlers
	std::shared_ptr<PadHandlerBase> m_handler;
	std::mutex m_handler_mutex;
	std::string m_device_name;
	std::string m_buddy_device_name;
	std::string m_config_file;
	QTimer m_timer_pad_refresh;
	int m_last_player_id = 0;

	// Remap Timer
	static constexpr int MAX_SECONDS = 5;
	int m_seconds = MAX_SECONDS;
	QTimer m_remap_timer;
	binding_mode m_binding_mode = binding_mode::single;

	// Mouse Move
	QPoint m_last_pos;

	// Input timer. Updates the GUI with input values
	QTimer m_timer_input;
	std::mutex m_input_mutex;
	struct input_callback_data
	{
		PadHandlerBase::connection status = PadHandlerBase::connection::disconnected;
		bool has_new_data = false;
		std::string pad_name;
		u32 battery_level = 0;
		std::array<int, 6> preview_values{};
		std::vector<bool> pressed_mappings; // Same order as s_preview_buttons
		pad_capabilities capabilities{};

		struct input_values
		{
			u32 button_id = button_ids::id_pad_begin;
			std::map<std::string, u16> buttons;
			std::array<std::pair<std::string, u16>, 2> sticks{};
		};
		std::vector<input_values> values;
	} m_input_callback_data;

	// Input thread. Its Callback handles the input
	std::unique_ptr<named_thread<std::function<void()>>> m_input_thread;
	enum class input_thread_state { paused, pausing, active };
	atomic_t<input_thread_state> m_input_thread_state{input_thread_state::paused};

	void start_input_thread();
	void pause_input_thread();

	std::pair<QStringList, QString> get_config_files();

	bool save(bool check_duplicates);
	void SaveExit();
	void CancelExit();

	// Set vibrate data while keeping the current color
	void SetPadData(u8 large_motor, u8 small_motor, bool led_battery_indicator = false);

	/** Update all the Button Labels with current button mapping */
	void UpdateLabels(bool is_reset = false);

	pad_device_info get_pad_info(QComboBox* combo, int index);
	void switch_pad_info(int index, pad_device_info info, bool is_connected);
	void SwitchPadInfo(std::string_view name, bool is_connected);

	/** Enable/Disable Buttons while trying to remap an other */
	void SwitchButtons(bool is_enabled);

	/** Resets the view to default. Resets the Remap Timer */
	void ReactivateButtons();

	void InitButtons();
	void InitSkateboardDialog();
	void ReloadButtons();

	/** Repaints a stick deadzone preview label */
	void RepaintPreviewLabel(QLabel* label, int deadzone, int anti_deadzone, int desired_width, int x, int y, int squircle, double multiplier) const;

	/** Repaints the preview bars and values of both triggers */
	void RepaintTriggerPreviews();
	void RepaintTriggerPreview(QLabel* bar, QLabel* label, int value, int threshold) const;

	/** Returns the area of a button in the coordinates of the controller image */
	static QPainterPath GetControllerButtonPath(u32 button_id);

	/** Renders the outlines of the controller image */
	void UpdateControllerPixmap();

	/** Repaints the controller image if the highlighted buttons changed */
	void HighlightButtons(std::set<u32> button_ids);
	void RepaintController();

	/** Tracks the pressed keys and mouse buttons of the keyboard handler in order to highlight the mapped buttons */
	void HandleKeyboardPreview(const QEvent* event);

	QString GetLocalizedPadHandler(const QString& original, pad_handler handler);
	QString GetLocalizedPadName(pad_handler handler, const QString& original, usz index);

	/** Checks if the port at the given index is already reserved by the application as custom controller (ldd pad) */
	bool GetIsLddPad(u32 index) const;

	/** Returns the current player index */
	u32 GetPlayerIndex() const;

	/** Returns the current player config */
	cfg_pad& GetPlayerConfig() const;

	/** Sets the device name (member and config) */
	void SetDeviceName(const std::string& name);

	/** Gets the device name from config */
	std::string GetDeviceName() const;

	/** Resizes the dialog. We need to do this because the main scroll area can't determine the size on its own. */
	void ResizeDialog();

	/** Shows the description of the given widget or of its closest subscribed parent, or the default description */
	void UpdateDescription(QWidget* widget);
	void SetDescription(const QString& description);

	/** Scrolls long descriptions automatically */
	void ScrollDescription();

	/** Register a widget for tooltips */
	void SubscribeTooltip(QObject* object, const QString& tooltip);

	/** Used to keep all tooltip subscriptions in one place. */
	void SubscribeTooltips();

protected:
	void showEvent(QShowEvent* event) override;

	/** Handle keyboard handler input */
	void keyPressEvent(QKeyEvent* keyEvent) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;
	bool eventFilter(QObject* object, QEvent* event) override;
	void closeEvent(QCloseEvent* event) override;
};
