#include "stdafx.h"
#include "controller_svg_renderer.h"
#include "qt_utils.h"
#include "Emu/Io/PadHandler.h"

#include <QApplication>
#include <QFile>
#include <QPainter>
#include <QRegularExpression>
#include <QSvgRenderer>

#include <cmath>
#include <functional>
#include <map>

LOG_CHANNEL(gui_log, "GUI");

controller_svg_renderer::controller_svg_renderer()
{
	const QColor color = gui::utils::get_foreground_color();
	const QColor highlight_color = QApplication::palette().color(QPalette::Highlight);

	m_color = gui::utils::get_label_color("l_controller", color, color);
	m_highlight_color = gui::utils::get_label_color("l_controller_pressed", highlight_color, highlight_color);

	const QString path = QStringLiteral(":/Icons/DualShock_3.svg");

	if (QFile svg_file(path); svg_file.open(QIODevice::ReadOnly))
	{
		m_svg = QString::fromUtf8(svg_file.readAll());
	}
	else
	{
		gui_log.error("controller_svg_renderer: failed to open '%s'", path.toStdString());
	}
}

bool controller_svg_renderer::update_highlights(const pad_emulated_values& emulated)
{
	if (!is_valid()) return false;

	static const std::map<std::pair<u32, u32>, svg_element> svg_elements =
	{
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_LEFT },     { "DpadButtonLeft", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_DOWN },     { "DpadButtonBottom", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_RIGHT },    { "DpadButtonRight", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_UP },       { "DpadButtonTop", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_START },    { "StartButton" } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_SELECT },   { "SelectButton" } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_PS },       { "PSButton" } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_L3 },       { "LeftJoystickInner" } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_R3 },       { "RightJoystickInner" } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_L1 },       { "LeftShoulderButton", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_R1 },       { "RightShoulderButton", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_L2 },       { "LeftTrigger", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_R2 },       { "RightTrigger", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_SQUARE },   { "ButtonBorder1", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_CIRCLE },   { "ButtonBorder2", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_TRIANGLE }, { "ButtonBorder3", highlight_mode::fill, true } },
		{ { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_CROSS },    { "ButtonBorder4", highlight_mode::fill, true } },
	};

	static const std::array<QString, 2> stick_ring_elements = { QStringLiteral("LeftJoystickMiddle"), QStringLiteral("RightJoystickMiddle") };

	static constexpr double max_tilt = 8.0;

	std::map<QString, highlight> highlights;
	std::array<stick_tilt, 2> stick_tilts{};

	if (emulated.valid)
	{
		for (const pad_emulated_values::button& button : emulated.buttons)
		{
			if (!button.pressed)
			{
				continue;
			}

			const auto it = svg_elements.find({ button.offset, button.key_code });
			if (it == svg_elements.cend())
			{
				continue;
			}

			const svg_element& element = it->second;

			// Round the pressure to whole steps, so that small changes in the analog value don't cause a repaint.
			int level = pressure_steps;

			if (element.pressure_sensitive)
			{
				level = std::max(static_cast<int>(std::round(std::min(button.value, u16{255}) * pressure_steps / 255.0)), 1);
			}

			// Keep the strongest highlight if several buttons share an element
			if (const auto [highlight_it, inserted] = highlights.try_emplace(element.id, highlight{ element.mode, level }); !inserted)
			{
				highlight_it->second.level = std::max(highlight_it->second.level, level);
			}
		}

		for (usz i = 0; i < stick_tilts.size(); i++)
		{
			double x = (emulated.sticks[i * 2] - 127.5) / 127.5;
			double y = (emulated.sticks[i * 2 + 1] - 127.5) / 127.5;

			// Keep the stick cap inside the outer circle. A squircled stick can reach the corners.
			if (const double length = std::hypot(x, y); length > 1.0)
			{
				x /= length;
				y /= length;
			}

			// Round to whole svg units, so that small changes in the analog value don't cause a repaint
			stick_tilts[i].x = static_cast<int>(std::round(x * max_tilt));
			stick_tilts[i].y = static_cast<int>(std::round(y * max_tilt));

			if (stick_tilts[i].x || stick_tilts[i].y)
			{
				highlights[stick_ring_elements[i]] = highlight{ highlight_mode::ring, pressure_steps };
			}
		}
	}

	if (highlights == m_highlights && stick_tilts == m_stick_tilts)
	{
		return false;
	}

	m_highlights = std::move(highlights);
	m_stick_tilts = stick_tilts;
	return true;
}

QPixmap controller_svg_renderer::render(const QSize& size, qreal device_pixel_ratio) const
{
	if (!is_valid() || size.isEmpty())
	{
		return {};
	}

	static const QRegularExpression fill_regex(QStringLiteral(R"(\bfill="[^"]*")"));
	static const QRegularExpression stroke_regex(QStringLiteral(R"(\bstroke="[^"]*")"));
	static const QRegularExpression radius_regex(QStringLiteral(R"re(\br="([^"]*)")re"));

	QString svg = m_svg;
	svg.replace(QStringLiteral("\"black\""), QStringLiteral("\"%0\"").arg(m_color.name(QColor::HexRgb)));

	const auto edit_element = [&svg](const QString& element_id, const std::function<void(QString& tag, const QString& id_attribute)>& edit)
	{
		const QString id_attribute = QStringLiteral("id=\"%0\"").arg(element_id);
		const QRegularExpression tag_regex(QStringLiteral(R"(<[^<>]*\b%0[^<>]*>)").arg(QRegularExpression::escape(id_attribute)));
		const QRegularExpressionMatch match = tag_regex.match(svg);

		if (!match.hasMatch())
		{
			gui_log.error("controller_svg_renderer: element '%s' not found", element_id.toStdString());
			return;
		}

		QString tag = match.captured(0);
		edit(tag, id_attribute);
		svg.replace(match.capturedStart(), match.capturedLength(), tag);
	};

	const QString highlight_color = m_highlight_color.name(QColor::HexRgb);
	static constexpr double min_pressure_opacity = 0.2;

	for (const auto& [element_id, element_highlight] : m_highlights)
	{
		edit_element(element_id, [&](QString& tag, const QString& id_attribute)
		{
			switch (element_highlight.mode)
			{
			case highlight_mode::fill:
			{
				tag.replace(fill_regex, QStringLiteral("fill=\"%0\"").arg(highlight_color));

				if (element_highlight.level < pressure_steps)
				{
					const double fraction = std::max(element_highlight.level, 0) / static_cast<double>(pressure_steps);
					const double opacity = min_pressure_opacity + (1.0 - min_pressure_opacity) * fraction;
					tag.replace(id_attribute, id_attribute + QStringLiteral(" fill-opacity=\"%0\"").arg(opacity));
				}
				break;
			}
			case highlight_mode::ring:
			{
				static constexpr double ring_width = 3.0;

				const QRegularExpressionMatch match = radius_regex.match(tag);
				bool ok = false;
				const double radius = match.hasMatch() ? match.captured(1).toDouble(&ok) : 0.0;

				if (!ok)
				{
					gui_log.error("controller_svg_renderer: element '%s' has no valid radius", element_id.toStdString());
					break;
				}

				tag.replace(match.capturedStart(), match.capturedLength(), QStringLiteral("r=\"%0\"").arg(radius - ring_width / 2.0));
				tag.replace(stroke_regex, QStringLiteral("stroke=\"%0\"").arg(highlight_color));
				tag.replace(id_attribute, id_attribute + QStringLiteral(" stroke-width=\"%0\"").arg(ring_width));
				break;
			}
			}
		});
	}

	static const std::array<std::array<QString, 2>, 2> stick_cap_elements =
	{{
		{ QStringLiteral("LeftJoystickMiddle"), QStringLiteral("LeftJoystickInner") },
		{ QStringLiteral("RightJoystickMiddle"), QStringLiteral("RightJoystickInner") },
	}};

	for (usz i = 0; i < m_stick_tilts.size(); i++)
	{
		const stick_tilt& tilt = m_stick_tilts[i];

		if (!tilt.x && !tilt.y)
		{
			continue;
		}

		const QString transform = QStringLiteral(" transform=\"translate(%0 %1)\"").arg(tilt.x).arg(tilt.y);

		for (const QString& element_id : stick_cap_elements[i])
		{
			edit_element(element_id, [&transform](QString& tag, const QString& id_attribute)
			{
				tag.replace(id_attribute, id_attribute + transform);
			});
		}
	}

	QSvgRenderer renderer(svg.toUtf8());
	renderer.setAspectRatioMode(Qt::KeepAspectRatio);
	device_pixel_ratio = std::max(device_pixel_ratio, 1.0);
	QPixmap pixmap((QSizeF(size) * device_pixel_ratio).toSize());
	pixmap.setDevicePixelRatio(device_pixel_ratio);
	pixmap.fill(Qt::transparent);
	QPainter painter(&pixmap);
	painter.setRenderHints(QPainter::TextAntialiasing | QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
	renderer.render(&painter, QRectF(QPointF(0, 0), QSizeF(size)));
	painter.end();
	return pixmap;
}
