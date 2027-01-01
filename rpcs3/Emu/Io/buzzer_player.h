#pragma once

#include "util/types.hpp"

class buzzer_player
{
public:
	buzzer_player();
	~buzzer_player();

	buzzer_player(const buzzer_player&) = delete;
	buzzer_player& operator=(const buzzer_player&) = delete;

	void play_beep_1();
	void play_beep_3();
	void play_periodic_burst();
	void play_short_long_alert();
	void play_descending_alert();
	void play_chromatic_siren();
	void play_arpeggio();
	void play_scale();
	void play_click();
	void play_count(u32 count);
	void play_high_scale();
	void stop();

	void check_device();

	static void notify_settings_changed();

private:
	u64 m_instance_id = 0;
};
