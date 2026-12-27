#pragma once

#include "util/types.hpp"

#include <QColor>
#include <QPixmap>
#include <QString>

#include <array>
#include <map>
#include <vector>

struct pad_emulated_values;

class controller_svg_renderer
{
public:
	controller_svg_renderer();

	bool update_highlights(const pad_emulated_values& emulated);

	QPixmap render(const QSize& size, qreal device_pixel_ratio) const;

private:
	bool is_valid() const { return !m_svg.isEmpty(); }

	enum class highlight_mode
	{
		fill,   // Fill the element
		ring,   // Paint the ring between a stick's middle and inner circle
	};

	struct svg_element
	{
		QString id;
		highlight_mode mode = highlight_mode::fill;
		bool pressure_sensitive = false; // The intensity of the highlight depends on how far the button is pressed
	};

	static constexpr int pressure_steps = 32;

	struct highlight
	{
		highlight_mode mode = highlight_mode::fill;
		int level = pressure_steps; // From 1 to pressure_steps

		bool operator==(const highlight&) const = default;
	};

	struct stick_tilt
	{
		int x = 0;
		int y = 0;

		bool operator==(const stick_tilt&) const = default;
	};

	QString m_svg;
	QColor m_color;
	QColor m_highlight_color;
	std::map<QString, highlight> m_highlights; // Highlighted elements by id
	std::array<stick_tilt, 2> m_stick_tilts{}; // Left stick, right stick
};
