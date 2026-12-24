#include "srtla-dock.hpp"
#include "stats-json.hpp"

#include "network-monitor.hpp"
#include "branding-config.hpp"
#include "taskbar-overlay.hpp"

#include <obs.h>
#include <obs-encoder.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>

#include <QCheckBox>
#include <QCloseEvent>
#include <QEvent>
#include <QInputDialog>
#include <QIcon>
#include <QPixmap>
#include <QTransform>
#include <QMessageBox>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStackedWidget>
#include <QAbstractItemView>
#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSizePolicy>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <cstdio>
#include <QToolButton>
#include <QMetaObject>
#include <QVBoxLayout>
#include <QGridLayout>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <vector>

extern "C" std::uint64_t srtla_output_link_id(const char *adapter_id);
extern "C" int srtla_output_set_link_enabled(struct obs_output *output, std::uint64_t link_id, bool enabled);
extern "C" int srtla_output_set_bitrate_control(struct obs_output *output, bool automatic,
	                                            int manual_bitrate_kbps);
extern "C" int srtla_output_set_max_bitrate(struct obs_output *output, int max_bitrate_kbps);
extern "C" int srtla_output_update_adapters(struct obs_output *output);
extern "C" std::size_t srtla_output_copy_stats_json(struct obs_output *output, char *buffer, std::size_t capacity);
void srtla_websocket_emit_status_json(const char *json);

namespace {

constexpr char config_section[] = "SrtlaOutput";

config_t *profile_config()
{
	return obs_frontend_get_profile_config();
}

QString profile_string(const char *name, const QString &fallback = {})
{
	auto *config = profile_config();
	if (!config || !config_has_user_value(config, config_section, name))
		return fallback;
	const char *value = config_get_string(config, config_section, name);
	return value ? QString::fromUtf8(value) : fallback;
}

// "Now" summary line, in Arabic (escapes keep the source encoding-independent).
QString format_now_line(double offered, double delivered, double target)
{
	return QStringLiteral("\u0627\u0644\u0622\u0646 \u00b7 \u0627\u0644\u0645\u0639\u0631\u0648\u0636 %1 \u0645\u064a\u063a\u0627\u0628\u062a/\u062b \u00b7 \u0627\u0644\u0645\u064f\u0633\u0644\u064e\u0651\u0645 %2 \u0645\u064a\u063a\u0627\u0628\u062a/\u062b \u00b7 \u0647\u062f\u0641 \u0627\u0644\u062a\u062d\u0643\u0645 %3 \u0645\u064a\u063a\u0627\u0628\u062a/\u062b")
		.arg(offered, 0, 'f', 1)
		.arg(delivered, 0, 'f', 1)
		.arg(target, 0, 'f', 1);
}

// Gear icon drawn in code: always centred, never clipped, no font dependency.
QIcon make_gear_icon(const QColor &normal, const QColor &hover)
{
	const auto render = [](const QColor &color) {
		constexpr int logical = 24;
		constexpr int scale = 4;
		QPixmap pixmap(logical * scale, logical * scale);
		pixmap.setDevicePixelRatio(scale);
		pixmap.fill(Qt::transparent);
		QPainter painter(&pixmap);
		painter.setRenderHint(QPainter::Antialiasing, true);
		painter.translate(logical / 2.0, logical / 2.0);
		QPainterPath gear;
		gear.addEllipse(QPointF(0.0, 0.0), 7.0, 7.0);
		for (int i = 0; i < 8; ++i) {
			QPainterPath tooth;
			tooth.addRoundedRect(QRectF(-2.0, -10.5, 4.0, 5.0), 0.8, 0.8);
			QTransform rotation;
			rotation.rotate(i * 45.0);
			gear = gear.united(rotation.map(tooth));
		}
		QPainterPath hole;
		hole.addEllipse(QPointF(0.0, 0.0), 3.0, 3.0);
		gear = gear.subtracted(hole);
		painter.fillPath(gear, color);
		painter.end();
		return pixmap;
	};
	QIcon icon;
	icon.addPixmap(render(normal), QIcon::Normal);
	icon.addPixmap(render(hover), QIcon::Active);
	return icon;
}

QString server_host_from_url(const QString &url)
{
	QString rest = url;
	const int scheme = rest.indexOf(QStringLiteral("://"));
	if (scheme >= 0)
		rest.remove(0, scheme + 3);
	const int suffix = rest.indexOf(QRegularExpression(QStringLiteral("[?/]")));
	if (suffix >= 0)
		rest.truncate(suffix);
	if (rest.startsWith(QLatin1Char('['))) {
		const int close = rest.indexOf(QLatin1Char(']'));
		return close > 0 ? rest.mid(1, close - 1) : rest;
	}
	const int colon = rest.lastIndexOf(QLatin1Char(':'));
	if (colon >= 0)
		rest.truncate(colon);
	return rest;
}

// Text that may reach the screen (errors, states, tooltips) is passed through
// here so the server address, stream ID and protocol names are never shown.
QString visible_text(QString text)
{
	static const QString host = server_host_from_url(QString::fromUtf8(PLAYLINK_SERVER_URL));
	static const QString streamId = QString::fromUtf8(PLAYLINK_STREAM_ID);
	if (!host.isEmpty())
		text.replace(host, QStringLiteral("server"), Qt::CaseInsensitive);
	static const QRegularExpression serverPort(QStringLiteral(R"(\bserver:\d+\b)"));
	text.replace(serverPort, QStringLiteral("server"));
	if (streamId.size() >= 3)
		text.replace(streamId, QStringLiteral("***"), Qt::CaseInsensitive);
	static const QRegularExpression address(QStringLiteral(R"(\b\d{1,3}(?:\.\d{1,3}){3}(?::\d+)?\b)"));
	text.replace(address, QStringLiteral("server"));
	static const QRegularExpression function(QStringLiteral(R"(\bsrt_[a-z_]+\b:?\s*)"),
		QRegularExpression::CaseInsensitiveOption);
	text.remove(function);
	static const QRegularExpression receiver(QStringLiteral(R"(\bSRT(?:LA)?\s+receiver\b)"),
		QRegularExpression::CaseInsensitiveOption);
	text.replace(receiver, QStringLiteral("Server"));
	static const QRegularExpression protocol(QStringLiteral(R"(\bSRT(?:LA)?\b)"),
		QRegularExpression::CaseInsensitiveOption);
	text.replace(protocol, QStringLiteral("link"));
	return text;
}

bool profile_bool(const char *name, bool fallback)
{
	auto *config = profile_config();
	return config && config_has_user_value(config, config_section, name)
		? config_get_bool(config, config_section, name)
		: fallback;
}

int profile_int(const char *name, int fallback)
{
	auto *config = profile_config();
	return config && config_has_user_value(config, config_section, name)
		? static_cast<int>(config_get_int(config, config_section, name))
		: fallback;
}

void save_profile_config()
{
	auto *config = profile_config();
	if (config && config_save_safe(config, "tmp", nullptr) != CONFIG_SUCCESS)
		blog(LOG_WARNING, "[PlayLink-Smart] Failed to save dock settings");
}

bool is_supported_video_codec(const char *codec)
{
	return codec && (strcmp(codec, "h264") == 0 || strcmp(codec, "hevc") == 0);
}

bool is_supported_audio_codec(const char *codec)
{
	return codec && (strcmp(codec, "aac") == 0 || strcmp(codec, "opus") == 0);
}

void select_combo_data(QComboBox *combo, const QString &value)
{
	if (!value.isEmpty()) {
		const int index = combo->findData(value);
		if (index >= 0)
			combo->setCurrentIndex(index);
	}
}

obs_output_t *get_encoder_source_output(const QString &)
{
	return obs_frontend_get_streaming_output();
}

// Builds video/audio encoders from OBS's own saved Output settings (Advanced
// mode, "Streaming" tab): encoder id, its settings file (streamEncoder.json),
// output rescale and the streaming audio track. OBS only creates its stream
// output object the first time it streams, so obs_frontend_get_streaming_output()
// can be null even though these settings exist.
bool create_encoders_from_obs_streaming_settings(obs_encoder_t **video_out, obs_encoder_t **audio_out,
						 int *audio_bitrate_kbps)
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return false;
	const char *mode = config_get_string(config, "Output", "Mode");
	if (!mode || QString::fromUtf8(mode).compare(QStringLiteral("Advanced"), Qt::CaseInsensitive) != 0)
		return false;
	const char *video_id = config_get_string(config, "AdvOut", "Encoder");
	if (!video_id || !*video_id)
		return false;

	obs_data_t *video_settings = nullptr;
	if (char *profile_path = obs_frontend_get_current_profile_path()) {
		const QByteArray file = (QString::fromUtf8(profile_path) + QStringLiteral("/streamEncoder.json")).toUtf8();
		bfree(profile_path);
		video_settings = obs_data_create_from_json_file_safe(file.constData(), "bak");
	}
	if (!video_settings)
		video_settings = obs_encoder_defaults(video_id);
	if (!video_settings)
		video_settings = obs_data_create();
	obs_encoder_t *video = obs_video_encoder_create(video_id, "playlink_obs_stream_video", video_settings, nullptr);
	obs_data_release(video_settings);
	if (!video)
		return false;
	obs_encoder_set_video(video, obs_get_video());
	if (config_get_bool(config, "AdvOut", "Rescale")) {
		unsigned width = 0;
		unsigned height = 0;
		const char *resolution = config_get_string(config, "AdvOut", "RescaleRes");
		if (resolution && std::sscanf(resolution, "%ux%u", &width, &height) == 2 && width > 0 && height > 0)
			obs_encoder_set_scaled_size(video, width, height);
	}

	obs_encoder_t *audio = nullptr;
	int bitrate = 128;
	const char *audio_id = config_get_string(config, "AdvOut", "AudioEncoder");
	if (audio_id && *audio_id) {
		int track = static_cast<int>(config_get_int(config, "AdvOut", "TrackIndex"));
		if (track < 1 || track > 6)
			track = 1;
		const QByteArray key = QStringLiteral("Track%1Bitrate").arg(track).toUtf8();
		const int configured = static_cast<int>(config_get_uint(config, "AdvOut", key.constData()));
		if (configured > 0)
			bitrate = configured;
		obs_data_t *audio_settings = obs_data_create();
		obs_data_set_int(audio_settings, "bitrate", bitrate);
		audio = obs_audio_encoder_create(audio_id, "playlink_obs_stream_audio", audio_settings, track - 1, nullptr);
		obs_data_release(audio_settings);
		if (!audio) {
			obs_encoder_release(video);
			return false;
		}
		obs_encoder_set_audio(audio, obs_get_audio());
	}
	*video_out = video;
	*audio_out = audio;
	*audio_bitrate_kbps = bitrate;
	return true;
}

// Arabic label for the per-adapter state column (unknown values are shown as received).
QString link_state_label(const QString &state)
{
	if (state == QStringLiteral("Ready")) return QStringLiteral("\u062c\u0627\u0647\u0632"); // جاهز
	if (state == QStringLiteral("Offline")) return QStringLiteral("\u063a\u064a\u0631 \u0645\u062a\u0635\u0644"); // غير متصل
	if (state == QStringLiteral("Standby")) return QStringLiteral("\u0627\u062d\u062a\u064a\u0627\u0637\u064a"); // احتياطي
	if (state == QStringLiteral("Live")) return QStringLiteral("\u0646\u0634\u0637"); // نشط
	if (state == QStringLiteral("Stalled")) return QStringLiteral("\u0645\u062a\u0639\u062b\u0631"); // متعثر
	if (state == QStringLiteral("Warming")) return QStringLiteral("\u0642\u064a\u062f \u0627\u0644\u062a\u0647\u064a\u0626\u0629"); // قيد التهيئة
	if (state == QStringLiteral("Degraded")) return QStringLiteral("\u0636\u0639\u064a\u0641"); // ضعيف
	if (state == QStringLiteral("Idle")) return QStringLiteral("\u062e\u0627\u0645\u0644"); // خامل
	if (state == QStringLiteral("Connecting")) return QStringLiteral("\u062c\u0627\u0631\u064d \u0627\u0644\u0627\u062a\u0635\u0627\u0644"); // جارٍ الاتصال
	if (state == QStringLiteral("Reconnecting")) return QStringLiteral("\u0625\u0639\u0627\u062f\u0629 \u0627\u0644\u0627\u062a\u0635\u0627\u0644"); // إعادة الاتصال
	if (state == QStringLiteral("Starting")) return QStringLiteral("\u062c\u0627\u0631\u064d \u0627\u0644\u0628\u062f\u0621"); // جارٍ البدء
	if (state == QStringLiteral("Error")) return QStringLiteral("\u062e\u0637\u0623"); // خطأ
	return state;
}

} // namespace

class SparklineWidget final : public QWidget {
public:
	explicit SparklineWidget(QWidget *parent = nullptr) : QWidget(parent)
	{
		setMinimumSize(48, 10);
		setMaximumHeight(12);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

	void setHistory(const std::deque<double> &values, const std::deque<double> &reference = {}, bool stepped = false,
			 int windowSeconds = 60, QColor valueColor = QColor(130, 185, 255))
	{
		values_ = values;
		reference_ = reference;
		stepped_ = stepped;
		windowSeconds_ = std::max(1, windowSeconds);
		valueColor_ = std::move(valueColor);
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		const QRectF area = QRectF(rect()).adjusted(2.0, 2.0, -2.0, -2.0);
		if (area.width() < 2.0 || area.height() < 2.0)
			return;
		if (values_.size() < 2) {
			painter.setPen(palette().color(QPalette::WindowText));
			painter.drawText(area, Qt::AlignCenter, QStringLiteral("—"));
			return;
		}

		double minimum = std::numeric_limits<double>::infinity();
		double maximum = -std::numeric_limits<double>::infinity();
		const auto inspect = [&](const std::deque<double> &series) {
			for (const double value : series) {
				if (!std::isfinite(value))
					continue;
				minimum = std::min(minimum, value);
				maximum = std::max(maximum, value);
			}
		};
		inspect(values_);
		inspect(reference_);
		if (!std::isfinite(minimum) || !std::isfinite(maximum))
			return;
		if (maximum - minimum < 0.001) {
			const double padding = std::max(1.0, std::abs(maximum) * 0.08);
			minimum -= padding;
			maximum += padding;
		} else {
			const double padding = (maximum - minimum) * 0.10;
			minimum -= padding;
			maximum += padding;
		}

		painter.setPen(QPen(palette().color(QPalette::Mid), 1.0));
		painter.drawLine(QPointF(area.left(), area.bottom()), QPointF(area.right(), area.bottom()));
		const auto drawSeries = [&](const std::deque<double> &series, const QColor &color, Qt::PenStyle style) {
			if (series.size() < 2)
				return;
			QPainterPath path;
			bool started = false;
			QPointF previous;
			for (size_t index = 0; index < series.size(); ++index) {
				const double value = series[index];
				if (!std::isfinite(value)) {
					started = false;
					continue;
				}
				const double elapsed = static_cast<double>(windowSeconds_ - static_cast<int>(series.size()) + static_cast<int>(index));
				const double x = area.left() + elapsed * area.width() / std::max(1, windowSeconds_ - 1);
				const double y = area.bottom() - (value - minimum) / (maximum - minimum) * area.height();
				const QPointF point(x, y);
				if (!started) {
					path.moveTo(point);
					started = true;
				} else if (stepped_) {
					path.lineTo(point.x(), previous.y());
					path.lineTo(point);
				} else {
					path.lineTo(point);
				}
				previous = point;
			}
			// Keep a narrow base-colored edge around each series so it remains
			// distinct over both the normal cell background and the row selection.
			painter.setPen(QPen(palette().color(QPalette::Window), 3.2, style, Qt::RoundCap, Qt::RoundJoin));
			painter.drawPath(path);
			painter.setPen(QPen(color, 1.5, style, Qt::RoundCap, Qt::RoundJoin));
			painter.drawPath(path);
		};
		drawSeries(reference_, QColor(225, 173, 82), Qt::DashLine);
		drawSeries(values_, valueColor_, Qt::SolidLine);
	}

private:
	std::deque<double> values_;
	std::deque<double> reference_;
	bool stepped_ = false;
	int windowSeconds_ = 60;
	QColor valueColor_{130, 185, 255};
};

class HistoryChartWidget final : public QWidget {
public:
	struct Series {
		QString name;
		std::deque<double> values;
		QColor color;
		Qt::PenStyle style = Qt::SolidLine;
	};

	explicit HistoryChartWidget(QWidget *parent = nullptr) : QWidget(parent)
	{
		setMinimumHeight(94);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}

	void setSeries(std::vector<Series> series, int windowSeconds)
	{
		series_ = std::move(series);
		windowSeconds_ = windowSeconds;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing);
		const QRectF bounds = QRectF(rect()).adjusted(2.0, 2.0, -2.0, -2.0);
		if (bounds.width() < 60.0 || bounds.height() < 35.0)
			return;

		size_t sampleCount = 0;
		for (const auto &series : series_)
			sampleCount = std::max(sampleCount, std::min(series.values.size(), static_cast<size_t>(windowSeconds_)));
		if (sampleCount < 2) {
			painter.setPen(palette().color(QPalette::WindowText));
			painter.drawText(bounds, Qt::AlignCenter, tr("No history yet"));
			return;
		}

		double minimum = std::numeric_limits<double>::infinity();
		double maximum = -std::numeric_limits<double>::infinity();
		for (const auto &series : series_) {
			const size_t count = std::min(series.values.size(), static_cast<size_t>(windowSeconds_));
			for (size_t index = series.values.size() - count; index < series.values.size(); ++index) {
				const double value = series.values[index];
				if (!std::isfinite(value))
					continue;
				minimum = std::min(minimum, value);
				maximum = std::max(maximum, value);
			}
		}
		if (!std::isfinite(minimum) || !std::isfinite(maximum)) {
			painter.setPen(palette().color(QPalette::Mid));
			painter.drawText(bounds, Qt::AlignCenter, tr("Waiting for telemetry"));
			return;
		}
		if (maximum - minimum < 0.001) {
			const double padding = std::max(1.0, std::abs(maximum) * 0.08);
			minimum = std::max(0.0, minimum - padding);
			maximum += padding;
		} else {
			const double padding = (maximum - minimum) * 0.10;
			minimum = std::max(0.0, minimum - padding);
			maximum += padding;
		}

		const QRectF plot = bounds.adjusted(34.0, 5.0, -5.0, -20.0);
		QColor grid = palette().color(QPalette::Midlight);
		grid.setAlpha(130);
		const QColor text = palette().color(QPalette::WindowText);
		for (int tick = 0; tick < 3; ++tick) {
			const double fraction = tick / 2.0;
			const double value = minimum + fraction * (maximum - minimum);
			const double y = plot.bottom() - fraction * plot.height();
			painter.setPen(QPen(grid, 1.0));
			painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
			painter.setPen(text);
			painter.drawText(QRectF(bounds.left(), y - 8.0, 29.0, 16.0), Qt::AlignRight | Qt::AlignVCenter,
				QString::number(value, 'f', maximum < 10.0 ? 1 : 0));
		}
		const std::array<QString, 3> times = {
			QStringLiteral("−%1s").arg(windowSeconds_),
			QStringLiteral("−%1s").arg(windowSeconds_ / 2), QStringLiteral("Now")};
		for (size_t tick = 0; tick < times.size(); ++tick) {
			const double x = plot.left() + tick * plot.width() / 2.0;
			painter.setPen(text);
			if (tick + 1 == times.size()) {
				// Last label ends exactly at the plot edge instead of being centred on it.
				painter.drawText(QRectF(plot.right() - 70.0, plot.bottom() + 2.0, 70.0, 16.0),
					Qt::AlignRight | Qt::AlignVCenter, times[tick]);
			} else {
				painter.drawText(QRectF(x - 35.0, plot.bottom() + 2.0, 70.0, 16.0),
					Qt::AlignHCenter | Qt::AlignVCenter, times[tick]);
			}
		}

		for (const auto &series : series_) {
			const size_t count = std::min(series.values.size(), static_cast<size_t>(windowSeconds_));
			if (count < 2)
				continue;
			const size_t start = series.values.size() - count;
			QPainterPath path;
			bool started = false;
			for (size_t index = 0; index < count; ++index) {
				const double value = series.values[start + index];
				if (!std::isfinite(value)) {
					started = false;
					continue;
				}
				const double elapsedOffset = static_cast<double>(windowSeconds_ - count + index);
				const double x = plot.left() + elapsedOffset * plot.width() /
					std::max(1, windowSeconds_ - 1);
				const double y = plot.bottom() - (value - minimum) * plot.height() / (maximum - minimum);
				if (!started) {
					path.moveTo(x, y);
					started = true;
				} else {
					path.lineTo(x, y);
				}
			}
			painter.setPen(QPen(series.color, 1.7, series.style, Qt::RoundCap, Qt::RoundJoin));
			painter.drawPath(path);
		}
	}

private:
	std::vector<Series> series_;
	int windowSeconds_ = 60;
};

namespace {

void append_sample(std::deque<double> &history, double value)
{
	history.push_back(value);
	while (history.size() > 900)
		history.pop_front();
}

std::deque<double> history_tail(const std::deque<double> &history, int seconds)
{
	const auto count = std::min(history.size(), static_cast<size_t>(seconds));
	return {history.end() - static_cast<std::ptrdiff_t>(count), history.end()};
}

QColor link_sparkline_color(int column)
{
	switch (column) {
	case 3: return QColor(111, 199, 164);  // NAK score
	case 4: return QColor(130, 185, 255);  // RTT
	case 5: return QColor(199, 146, 234);  // NAK rate
	case 6: return QColor(184, 196, 216);  // Offered
	case 7: return QColor(111, 199, 164);  // Delivered
	case 8: return QColor(225, 173, 82);   // CC target
	default: return QColor(130, 185, 255);
	}
}

void set_telemetry_cell(QTableWidget *table, int row, int column, const QString &value,
			const std::deque<double> &history, const std::deque<double> &reference = {}, int windowSeconds = 60)
{
	auto *cell = table->cellWidget(row, column);
	if (!cell) {
		cell = new QWidget(table);
		auto *cellLayout = new QVBoxLayout(cell);
		cellLayout->setContentsMargins(2, 1, 2, 1);
		cellLayout->setSpacing(0);
		auto *text = new QLabel(cell);
		text->setObjectName(QStringLiteral("telemetryValue"));
		text->setAlignment(Qt::AlignCenter);
		cellLayout->addWidget(text);
		auto *plot = new SparklineWidget(cell);
		plot->setObjectName(QStringLiteral("telemetryHistory"));
		plot->setToolTip(QObject::tr("Recent trend; independently scaled. Select a link for full history."));
		cellLayout->addWidget(plot);
		table->setCellWidget(row, column, cell);
	}
	if (auto *text = cell->findChild<QLabel *>(QStringLiteral("telemetryValue")))
		text->setText(value);
	if (auto *plot = cell->findChild<QWidget *>(QStringLiteral("telemetryHistory")))
		static_cast<SparklineWidget *>(plot)->setHistory(history_tail(history, windowSeconds), history_tail(reference, windowSeconds), false,
										 windowSeconds, link_sparkline_color(column));
}

// ABR state shown under the "التكيف" tile (Arabic).
QString abr_sparkline_label(const QString &state)
{
	if (state == QStringLiteral("Increasing")) return QStringLiteral("\u0632\u064a\u0627\u062f\u0629"); // زيادة
	if (state == QStringLiteral("Light congestion")) return QStringLiteral("\u062e\u0641\u064a\u0641"); // خفيف
	if (state == QStringLiteral("Heavy congestion")) return QStringLiteral("\u0645\u0631\u062a\u0641\u0639"); // مرتفع
	if (state == QStringLiteral("Severe congestion")) return QStringLiteral("\u0634\u062f\u064a\u062f"); // شديد
	if (state == QStringLiteral("Disconnected")) return QStringLiteral("\u063a\u064a\u0631 \u0645\u062a\u0635\u0644"); // غير متصل
	if (state == QStringLiteral("Waiting for SRT feedback")) return QStringLiteral("\u0627\u0646\u062a\u0638\u0627\u0631"); // انتظار
	return QStringLiteral("\u0645\u0633\u062a\u0642\u0631"); // مستقر (Stable)
}

double abr_sparkline_level(const QString &state)
{
	if (state == QStringLiteral("Increasing")) return 1.0;
	if (state == QStringLiteral("Light congestion")) return 2.0;
	if (state == QStringLiteral("Heavy congestion")) return 3.0;
	if (state == QStringLiteral("Severe congestion")) return 4.0;
	if (state == QStringLiteral("Disconnected")) return -1.0;
	if (state == QStringLiteral("Waiting for SRT feedback")) return 0.0;
	return 0.5;
}

} // namespace

SrtlaDock::SrtlaDock(QWidget *parent) : QWidget(parent)
{
	setObjectName(QStringLiteral("SrtlaOutputDock"));
	auto *rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(0, 0, 0, 0);
	stack_ = new QStackedWidget(this);
	rootLayout->addWidget(stack_);

	// --- Page 1: simple view (what the end user sees) ---------------------
	auto *simplePage = new QWidget(stack_);
	auto *simpleLayout = new QVBoxLayout(simplePage);
	simpleLayout->setContentsMargins(10, 8, 10, 8);
	simpleLayout->setSpacing(4);
	auto *brand = new QLabel(QString::fromUtf8(PLAYLINK_APP_NAME), simplePage);
	QFont brandFont = brand->font();
	brandFont.setPointSize(brandFont.pointSize() + 4);
	brandFont.setWeight(QFont::Bold);
	brand->setFont(brandFont);
	brand->setAlignment(Qt::AlignCenter);
	simpleStatus_ = new QLabel(tr("Ready"), simplePage);
	QFont statusFont = simpleStatus_->font();
	statusFont.setPointSize(statusFont.pointSize() + 2);
	statusFont.setWeight(QFont::DemiBold);
	simpleStatus_->setFont(statusFont);
	simpleStatus_->setAlignment(Qt::AlignCenter);
	simpleDetail_ = new QLabel(simplePage);
	simpleDetail_->setAlignment(Qt::AlignCenter);
	simpleDetail_->setWordWrap(true);
	simpleDetail_->setStyleSheet(QStringLiteral("color: #ffffff;"));
	simpleStart_ = new QPushButton(tr("Start"), simplePage);
	simpleStart_->setFixedHeight(40);
	QFont startFont = simpleStart_->font();
	startFont.setPointSize(startFont.pointSize() + 1);
	startFont.setWeight(QFont::DemiBold);
	simpleStart_->setFont(startFont);
	// Advanced settings: gear icon next to the start button.
	advancedButton_ = new QPushButton(simplePage);
	advancedButton_->setIcon(make_gear_icon(QColor(QStringLiteral("#d0d0d0")), QColor(QStringLiteral("#ffffff"))));
	advancedButton_->setIconSize(QSize(24, 24));
	advancedButton_->setToolTip(tr("Advanced settings"));
	advancedButton_->setFixedSize(40, 40);
	advancedButton_->setFlat(true);
	advancedButton_->setFocusPolicy(Qt::NoFocus);
	advancedButton_->setCursor(Qt::PointingHandCursor);
	advancedButton_->setStyleSheet(QStringLiteral(
		"QPushButton { border: none; background: transparent; padding: 0px; margin: 0px; }"
		"QPushButton:hover { background: transparent; }"
		"QPushButton:pressed { background: transparent; }"));
	simpleLayout->addWidget(brand);
	simpleLayout->addWidget(simpleStatus_);
	simpleLayout->addWidget(simpleDetail_);
	auto *simpleControls = new QHBoxLayout();
	simpleControls->setContentsMargins(0, 2, 0, 2);
	simpleControls->setSpacing(6);
	simpleControls->setAlignment(Qt::AlignVCenter);
	simpleControls->addWidget(simpleStart_, 1, Qt::AlignVCenter);
	simpleControls->addWidget(advancedButton_, 0, Qt::AlignVCenter);
	simpleLayout->addLayout(simpleControls);

	// Legend and caption above the chart (moved here from the advanced page).
	auto *simpleLegend = new QHBoxLayout();
	simpleLegend->setContentsMargins(0, 0, 0, 0);
	simpleLegend->setDirection(QBoxLayout::RightToLeft);
	simpleLegend->addStretch(1);
	const auto addSimpleLegendItem = [simpleLegend, simplePage](const QString &name, const QColor &color,
								    Qt::PenStyle style) {
		auto *swatch = new QLabel(style == Qt::DashLine ? QStringLiteral("\u2504\u2504")
								: QStringLiteral("\u2501\u2501"),
					  simplePage);
		swatch->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(color.name()));
		simpleLegend->addWidget(swatch);
		simpleLegend->addWidget(new QLabel(name, simplePage));
	};
	addSimpleLegendItem(QStringLiteral("\u0627\u0644\u0645\u0639\u0631\u0648\u0636"), QColor(184, 196, 216), Qt::SolidLine); // المعروض
	addSimpleLegendItem(QStringLiteral("\u0627\u0644\u0645\u064f\u0633\u0644\u064e\u0651\u0645"), QColor(111, 199, 164), Qt::SolidLine); // المسلّم
	addSimpleLegendItem(QStringLiteral("\u0647\u062f\u0641 \u0627\u0644\u062a\u062d\u0643\u0645"), QColor(225, 173, 82), Qt::DashLine); // هدف التحكم
	simpleLegend->addWidget(new QLabel(QStringLiteral("\u0645\u064a\u063a\u0627\u0628\u062a/\u062b \u00b7 \u0645\u0642\u064a\u0627\u0633 \u0645\u0634\u062a\u0631\u0643"), simplePage)); // ميغابت/ث · مقياس مشترك
	simpleLegend->addStretch(1);
	simpleLayout->addLayout(simpleLegend);
	auto *simpleCaption = new QLabel(QStringLiteral("\u0627\u0644\u0645\u0639\u0631\u0648\u0636 \u0648\u0627\u0644\u0645\u064f\u0633\u0644\u064e\u0651\u0645 \u0648\u0647\u062f\u0641 \u0627\u0644\u062a\u062d\u0643\u0645 \u0628\u0627\u0644\u0627\u0632\u062f\u062d\u0627\u0645"), simplePage); // المعروض والمُسلّم وهدف التحكم بالازدحام
	simpleCaption->setAlignment(Qt::AlignCenter);
	simpleCaption->setLayoutDirection(Qt::RightToLeft);
	simpleLayout->addWidget(simpleCaption);

	// Total throughput chart (all networks combined) for the simple page.
	simpleChart_ = new HistoryChartWidget(simplePage);
	simpleChart_->setMinimumHeight(70);
	simpleChart_->setMaximumHeight(140);
	simpleLayout->addWidget(simpleChart_, 1);
	simpleNow_ = new QLabel(simplePage);
	simpleNow_->setAlignment(Qt::AlignCenter);
	simpleNow_->setLayoutDirection(Qt::RightToLeft);
	simpleNow_->setWordWrap(true);
	simpleLayout->addWidget(simpleNow_);
	simpleLayout->addStretch(1);

	// --- Page 2: advanced view (encoder, bitrate, network adapters) -------
	auto *advancedPage = new QWidget();
	auto *layout = new QVBoxLayout(advancedPage);
	layout->setContentsMargins(6, 6, 6, 6);
	layout->setSpacing(4);
	backButton_ = new QPushButton(tr("← Back"), advancedPage);
	startStop_ = new QPushButton(tr("Start"), this);
	state_ = new QLabel(tr("Idle"), this);
	state_->setStyleSheet(QStringLiteral("font-weight: 600;"));

	auto *overview = new QFrame(this);
	overview->setFrameShape(QFrame::StyledPanel);
	auto *overviewBox = new QVBoxLayout(overview);
	overviewBox->setContentsMargins(6, 3, 6, 3);
	overviewBox->setSpacing(2);
	auto *statusBar = new QHBoxLayout();
	statusBar->setContentsMargins(0, 0, 0, 0);
	statusBar->addWidget(backButton_);
	statusBar->addWidget(state_);
	overviewTitle_ = new QLabel(QStringLiteral("\u0625\u062d\u0635\u0627\u0626\u064a\u0627\u062a \u0627\u0644\u0645\u062e\u0631\u062c \u062e\u0644\u0627\u0644 1 \u062f\u0642\u064a\u0642\u0629"), overview); // إحصائيات المخرج خلال 1 دقيقة
	statusBar->addStretch(1);
	statusBar->addWidget(overviewTitle_);
	statusBar->addStretch(1);
	statusBar->addWidget(startStop_);
	startStop_->setVisible(false); // start/stop lives on the simple page only
	overviewBox->addLayout(statusBar);
	overviewLayout_ = new QGridLayout();
	overviewLayout_->setContentsMargins(0, 0, 0, 0);
	overviewLayout_->setHorizontalSpacing(10);
	overviewLayout_->setVerticalSpacing(2);
	// Only ABR, Send queue and Video are shown (Arabic titles). The other three
	// tiles stay created and updated (Live status uses "Active links") but hidden.
	const std::array<QString, 6> metricNames = {
		QStringLiteral("\u0627\u0644\u062a\u0643\u064a\u0641"),                                     // التكيف
		tr("RTT / latency"),
		QStringLiteral("\u0637\u0627\u0628\u0648\u0631 \u0627\u0644\u0625\u0631\u0633\u0627\u0644"), // طابور الإرسال
		QStringLiteral("\u0641\u064a\u062f\u064a\u0648"),                                             // فيديو
		tr("Target"), tr("Active links")};
	const std::array<bool, 6> metricVisible = {true, false, true, true, false, false};
	for (int index = 0; index < static_cast<int>(metricNames.size()); ++index) {
		auto *tile = new QWidget(overview);
		metricTiles_[static_cast<size_t>(index)] = tile;
		auto *tileLayout = new QVBoxLayout(tile);
		tileLayout->setContentsMargins(0, 0, 0, 0);
		tileLayout->setSpacing(0);
		auto *title = new QLabel(metricNames[static_cast<size_t>(index)], tile);
		QFont titleFont = title->font();
		// Arabic titles are larger and bold so they stay clearly readable
		// (Arabic glyphs render smaller than Latin ones at the same point size).
		titleFont.setPointSize(metricVisible[static_cast<size_t>(index)] ? std::max(11, titleFont.pointSize() + 2)
										   : std::max(8, titleFont.pointSize() - 1));
		if (metricVisible[static_cast<size_t>(index)])
			titleFont.setWeight(QFont::Bold);
		title->setFont(titleFont);
		// Centre title and value so each value sits directly under its title, whatever
		// the text direction (Arabic titles would otherwise align right, Latin values left).
		title->setLayoutDirection(Qt::LeftToRight);
		title->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
		tile->setVisible(metricVisible[static_cast<size_t>(index)]);
		metricValues_[static_cast<size_t>(index)] = new QLabel(QStringLiteral("--"), tile);
		QFont valueFont = metricValues_[static_cast<size_t>(index)]->font();
		valueFont.setPointSize(valueFont.pointSize() + 1);
		valueFont.setWeight(QFont::DemiBold);
		metricValues_[static_cast<size_t>(index)]->setFont(valueFont);
		metricValues_[static_cast<size_t>(index)]->setMinimumWidth(55);
		metricValues_[static_cast<size_t>(index)]->setLayoutDirection(Qt::LeftToRight);
		metricValues_[static_cast<size_t>(index)]->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
		metricSparklines_[static_cast<size_t>(index)] = new SparklineWidget(tile);
		metricSparklines_[static_cast<size_t>(index)]->setToolTip(tr("Recent history; updates once per second"));
		tileLayout->addWidget(title);
		tileLayout->addWidget(metricValues_[static_cast<size_t>(index)]);
		tileLayout->addWidget(metricSparklines_[static_cast<size_t>(index)]);
	}
	overviewBox->addLayout(overviewLayout_);
	arrangeOverview();
	layout->addWidget(overview);

	auto *bitrateRow = new QHBoxLayout();
	bitrateRow->setContentsMargins(0, 0, 0, 0);
	autoBitrate_ = new QCheckBox(tr("Auto bitrate"), this);
	autoBitrate_->setChecked(true);
	auto *videoBitrateLabel = new QLabel(tr("Video bitrate"), this);
	manualBitrate_ = new QSpinBox(this);
	manualBitrate_->setRange(500, 100000);
	manualBitrate_->setValue(1500);
	manualBitrate_->setSuffix(tr(" kb/s"));
	manualBitrate_->setEnabled(false);
	videoBitrateLabel->setBuddy(manualBitrate_);
	maxBitrate_ = new QSpinBox(this);
	maxBitrate_->setRange(500, 30000);
	maxBitrate_->setValue(6000);
	maxBitrate_->setSingleStep(50);
	maxBitrate_->setSuffix(tr(" kb/s max"));
	// Auto bitrate is the only mode: the checkbox, the fixed "Video bitrate" label
	// and the manual field are kept as hidden helpers (profile/websocket code reads
	// them) and only the maximum bitrate is shown.
	autoBitrate_->setVisible(false);
	videoBitrateLabel->setVisible(false);
	manualBitrate_->setVisible(false);
	// Half of the row, aligned to the left.
	bitrateRow->addWidget(maxBitrate_, 1);
	bitrateRow->addStretch(1);
	layout->addLayout(bitrateRow);

	// The Encoder section is not shown: only "Streaming" is supported, so there is
	// nothing to change. The combo box still exists (hidden, outside the layout)
	// because profile load/save and toggleOutput() read it.
	auto *encoderBox = new QWidget(advancedPage);
	encoderBox->setVisible(false);
	encoderSource_ = new QComboBox(encoderBox);
	encoderSource_->addItem(tr("Streaming"), QStringLiteral("streaming"));
	loadProfile();

	auto *adapterHeader = new QHBoxLayout();
	adapterHeader->setContentsMargins(0, 0, 0, 0);
	auto *adapterTitle = new QLabel(QStringLiteral("\u0645\u062d\u0648\u0644\u0627\u062a \u0627\u0644\u0634\u0628\u0643\u0629"), this); // محولات الشبكة
	QFont sectionFont = adapterTitle->font();
	sectionFont.setWeight(QFont::DemiBold);
	adapterTitle->setFont(sectionFont);
	adapterCount_ = new QLabel(this);
	showAllAdapters_ = new QCheckBox(QStringLiteral("\u0639\u0631\u0636 \u0643\u0644 \u0627\u0644\u0645\u062d\u0648\u0644\u0627\u062a"), this); // عرض كل المحولات
	showAllAdapters_->setToolTip(tr("Include unchecked adapters in the list"));
	adapterHeader->addWidget(adapterTitle);
	adapterHeader->addWidget(adapterCount_);
	adapterHeader->addStretch(1);
	adapterHeader->addWidget(showAllAdapters_);
	layout->addLayout(adapterHeader);
	connect(showAllAdapters_, &QCheckBox::toggled, this, [this] { applyAdapterVisibility(); });
	// "Inline trends" hint removed on purpose (trendHint_ stays null) to save vertical space.

	links_ = new QTableWidget(this);
	links_->setColumnCount(9);
	links_->setHorizontalHeaderLabels({QStringLiteral("\u0627\u0633\u062a\u062e\u062f\u0627\u0645"), QStringLiteral("\u0627\u0644\u0645\u062d\u0648\u0644 / IP"), QStringLiteral("\u0627\u0644\u062d\u0627\u0644\u0629"), QStringLiteral("\u062f\u0631\u062c\u0629 NAK\n%"), QStringLiteral("\u0632\u0645\u0646 \u0627\u0644\u0627\u0633\u062a\u062c\u0627\u0628\u0629\n\u0645\u0644\u0644\u064a \u062b"), QStringLiteral("\u0645\u0639\u062f\u0644 NAK\n%"), QStringLiteral("\u0627\u0644\u0645\u0639\u0631\u0648\u0636\n\u0645\u064a\u063a\u0627\u0628\u062a/\u062b"), QStringLiteral("\u0627\u0644\u0645\u0633\u0644\u064e\u0651\u0645\n\u0645\u064a\u063a\u0627\u0628\u062a/\u062b"), QStringLiteral("\u0647\u062f\u0641 \u0627\u0644\u062a\u062d\u0643\u0645\n\u0645\u064a\u063a\u0627\u0628\u062a/\u062b")});
	links_->horizontalHeaderItem(3)->setToolTip(tr("Network path quality score used by the link scheduler."));
	links_->horizontalHeaderItem(5)->setToolTip(tr("Retransmission-request rate. Requests may be recovered; this is not final packet loss."));
	links_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	links_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
	links_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	for (int column = 3; column < links_->columnCount(); ++column)
		links_->horizontalHeader()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
	links_->verticalHeader()->setDefaultSectionSize(43);
	links_->verticalHeader()->setMinimumSectionSize(40);
	links_->setAlternatingRowColors(true);
	links_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	links_->setWordWrap(false);
	links_->setTextElideMode(Qt::ElideMiddle);
	links_->setSelectionBehavior(QAbstractItemView::SelectRows);
	links_->setSelectionMode(QAbstractItemView::SingleSelection);
	links_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	links_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
	connect(links_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
		if (!item || item->column() != 0)
			return;
		const auto *id_item = links_->item(item->row(), 1);
		if (!id_item)
			return;
		const auto key = id_item->data(Qt::UserRole).toString().toStdString();
		const bool enabled = item->checkState() == Qt::Checked;
		if (output_ && running_ && srtla_output_set_link_enabled(output_, srtla_output_link_id(key.c_str()), enabled) != 0) {
			QSignalBlocker blocker(links_);
			item->setCheckState(enabled ? Qt::Unchecked : Qt::Checked);
			return;
		}
		selected_[key] = enabled;
		saveSelectedLinks();
		applyAdapterVisibility();
	});
	connect(links_, &QTableWidget::itemSelectionChanged, this, [this] {
		const int row = links_->currentRow();
		const auto *identity = row >= 0 ? links_->item(row, 1) : nullptr;
		if (identity)
			selectedLinkKey_ = identity->data(Qt::UserRole).toString().toStdString();
		updateHistoryPanel();
	});
	layout->addWidget(links_);

	layout->addStretch(1);
	updateHistoryPanel();

	// Assemble the stacked pages. The advanced page scrolls in small docks.
	auto *advancedScroll = new QScrollArea(stack_);
	advancedScroll->setWidgetResizable(true);
	advancedScroll->setFrameShape(QFrame::NoFrame);
	advancedScroll->setWidget(advancedPage);
	stack_->addWidget(simplePage);
	stack_->addWidget(advancedScroll);
	stack_->setCurrentIndex(0);
	connect(advancedButton_, &QPushButton::clicked, this, &SrtlaDock::showAdvancedPage);
	connect(backButton_, &QPushButton::clicked, this, &SrtlaDock::showSimplePage);
	// Stopping a live stream from the dock asks for confirmation first.
	const auto confirmedToggle = [this] {
		if (running_ && !startInFlight_ && !retryPending_) {
			const auto answer = QMessageBox::question(this, QStringLiteral("\u0625\u064a\u0642\u0627\u0641 \u0627\u0644\u0628\u062b\u061f"), QStringLiteral("\u0647\u0644 \u0623\u0646\u062a \u0645\u062a\u0623\u0643\u062f \u0623\u0646\u0643 \u062a\u0631\u064a\u062f \u0625\u064a\u0642\u0627\u0641 \u0627\u0644\u0628\u062b\u061f"),
								  QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			if (answer != QMessageBox::Yes)
				return;
		}
		toggleOutput();
		syncSimpleView();
	};
	connect(startStop_, &QPushButton::clicked, this, confirmedToggle);
	connect(simpleStart_, &QPushButton::clicked, this, confirmedToggle);
	connect(autoBitrate_, &QCheckBox::toggled, this, [this](bool automatic) {
		manualBitrate_->setDisabled(automatic);
		if (settings_) {
			obs_data_set_bool(settings_, "auto_bitrate", automatic);
			obs_data_set_int(settings_, "bitrate", manualBitrate_->value());
		}
		if (!running_ || !output_)
			return;
		if (srtla_output_set_bitrate_control(output_, automatic, manualBitrate_->value()) == 0)
			return;
		{
			QSignalBlocker blocker(autoBitrate_);
			autoBitrate_->setChecked(!automatic);
		}
		manualBitrate_->setDisabled(autoBitrate_->isChecked());
		if (settings_)
			obs_data_set_bool(settings_, "auto_bitrate", autoBitrate_->isChecked());
		state_->setToolTip(tr("The selected encoder cannot change bitrate while active"));
	});
	connect(manualBitrate_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int bitrate_kbps) {
		if (settings_)
			obs_data_set_int(settings_, "bitrate", bitrate_kbps);
		if (!running_ || !output_ || autoBitrate_->isChecked())
			return;
		if (srtla_output_set_bitrate_control(output_, false, bitrate_kbps) != 0)
			state_->setToolTip(tr("The selected encoder cannot change bitrate while active"));
	});
	connect(maxBitrate_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int bitrate_kbps) {
		if (running_ && output_ && srtla_output_set_max_bitrate(output_, bitrate_kbps) != 0) {
			const int previous = settings_ ? static_cast<int>(obs_data_get_int(settings_, "max_bitrate")) : 6000;
			QSignalBlocker blocker(maxBitrate_);
			maxBitrate_->setValue(previous);
			state_->setToolTip(tr("The selected encoder cannot change bitrate while active"));
			return;
		}
		if (settings_)
			obs_data_set_int(settings_, "max_bitrate", bitrate_kbps);
	});
	manualBitrate_->setEnabled(!autoBitrate_->isChecked());
	timer_ = new QTimer(this);
	timer_->setInterval(1000);
	connect(timer_, &QTimer::timeout, this, [this] {
		refreshAdapters();
		refreshStatus();
		syncSimpleView();
		// Red "live" dot on the OBS taskbar icon while the stream is running.
		playlink::update_taskbar_overlay(static_cast<QWidget *>(obs_frontend_get_main_window()),
						 running_ && !startInFlight_);
		playlink::update_tray_icon_dot(static_cast<QWidget *>(obs_frontend_get_main_window()),
					       running_ && !startInFlight_);
	});
	refreshAdapters();
	syncSimpleView();
	updateSimpleChart();
	timer_->start();
	// Ask for confirmation when OBS is closed while the PlayLink stream is active,
	// like OBS itself does for its own streams.
	if (auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window()))
		mainWindow->installEventFilter(this);
}

SrtlaDock::~SrtlaDock()
{
	playlink::release_taskbar_overlay(static_cast<QWidget *>(obs_frontend_get_main_window()));
	playlink::release_tray_icon_dot();
	if (startThread_.joinable())
		startThread_.join();
	startInFlight_ = false;
	stopOutput();
	if (output_)
		obs_output_release(output_);
	if (settings_)
		obs_data_release(settings_);
}

bool SrtlaDock::eventFilter(QObject *watched, QEvent *event)
{
	auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (event->type() == QEvent::Close && mainWindow && watched == mainWindow &&
	    (running_ || startInFlight_) && !cancelStart_ && !exitConfirmed_) {
		if (exitDialogOpen_) {
			event->ignore();
			return true;
		}
		// Same setting and same message OBS uses for its own streams.
		bool confirm = true;
		if (auto *config = obs_frontend_get_user_config()) {
			if (config_has_user_value(config, "General", "ConfirmOnExit"))
				confirm = config_get_bool(config, "General", "ConfirmOnExit");
		}
		if (confirm && mainWindow->isVisible()) {
			const QString locale = QString::fromUtf8(obs_get_locale());
			const bool arabic = locale.startsWith(QStringLiteral("ar"), Qt::CaseInsensitive);
			const QString title = arabic ? QStringLiteral("\u0627\u0644\u062e\u0631\u0648\u062c \u0645\u0646 OBS\u061f") : QStringLiteral("Exit OBS?");
			const QString text = arabic ? QStringLiteral("OBS \u0646\u0634\u0637 \u062d\u0627\u0644\u064a\u064b\u0627. \u0633\u064a\u062a\u0645 \u0625\u064a\u0642\u0627\u0641 \u062c\u0645\u064a\u0639 \u0639\u0645\u0644\u064a\u0627\u062a \u0627\u0644\u0628\u062b \u0648\u0627\u0644\u062a\u0633\u062c\u064a\u0644. \u0647\u0644 \u0623\u0646\u062a \u0645\u062a\u0623\u0643\u062f \u0623\u0646\u0643 \u062a\u0631\u064a\u062f \u0627\u0644\u062e\u0631\u0648\u062c\u061f")
						    : QStringLiteral("OBS is currently active. All streams and recordings will be shut down. Are you sure you want to exit?");
			exitDialogOpen_ = true;
			const auto answer = QMessageBox::question(mainWindow, title, text,
								  QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			exitDialogOpen_ = false;
			if (answer != QMessageBox::Yes) {
				event->ignore();
				return true;
			}
			// Do not ask again while this exit is in progress.
			exitConfirmed_ = true;
			QTimer::singleShot(10000, this, [this] { exitConfirmed_ = false; });
		}
	}
	return QWidget::eventFilter(watched, event);
}

QByteArray SrtlaDock::websocketStatusJson()
{
	if (!running_ || !output_) {
		QJsonObject status;
		status.insert(QStringLiteral("running"), false);
		const auto dockState = state_ ? state_->text() : QString();
		const bool failedStart = dockState.startsWith(QStringLiteral("Error:"));
		status.insert(QStringLiteral("state"), failedStart ? QStringLiteral("Error") : QStringLiteral("Idle"));
		if (failedStart)
			status.insert(QStringLiteral("error"), dockState.mid(6).trimmed());
		status.insert(QStringLiteral("automatic_bitrate"), autoBitrate_->isChecked());
		status.insert(QStringLiteral("manual_bitrate_kbps"), manualBitrate_->value());
		status.insert(QStringLiteral("max_bitrate_kbps"), maxBitrate_->value());
		QJsonArray links;
		for (int row = 0; row < links_->rowCount(); ++row) {
			const auto *identity = links_->item(row, 1);
			if (!identity)
				continue;
			const auto adapterId = identity->data(Qt::UserRole).toString();
			QJsonObject link;
			link.insert(QStringLiteral("id"), QString::number(static_cast<qulonglong>(
				srtla_output_link_id(adapterId.toUtf8().constData()))));
			link.insert(QStringLiteral("label"), identity->text());
			link.insert(QStringLiteral("admin_enabled"), selected_[adapterId.toStdString()]);
			link.insert(QStringLiteral("connected"), false);
			link.insert(QStringLiteral("state"), QStringLiteral("Idle"));
			links.append(link);
		}
		status.insert(QStringLiteral("links"), links);
		return QJsonDocument(status).toJson(QJsonDocument::Compact);
	}
	const auto required = srtla_output_copy_stats_json(output_, nullptr, 0);
	if (required == 0)
		return {};
	QByteArray buffer(static_cast<qsizetype>(required), '\0');
	const auto actual = srtla_output_copy_stats_json(output_, buffer.data(), required);
	if (actual == 0 || actual > required)
		return {};
	QJsonParseError parseError{};
	const auto document = srtla::parse_stats_json(buffer, actual, &parseError);
	if (parseError.error != QJsonParseError::NoError || !document.isObject())
		return {};
	QByteArray json(buffer.constData(), static_cast<qsizetype>(actual - 1));
	const auto controlSettings = QStringLiteral("\"automatic_bitrate\":%1,\"manual_bitrate_kbps\":%2,\"max_bitrate_kbps\":%3,")
		.arg(autoBitrate_->isChecked() ? QStringLiteral("true") : QStringLiteral("false"))
		.arg(manualBitrate_->value())
		.arg(maxBitrate_->value()).toUtf8();
	json.insert(1, controlSettings);
	return json;
}

bool SrtlaDock::websocketSetOutputActive(bool active, QString &error)
{
	const auto isActive = [this] { return (running_ || startInFlight_) && !cancelStart_; };
	if (isActive() == active)
		return true;
	toggleOutput();
	if (isActive() != active) {
		error = state_ ? state_->text() : tr("Unable to change output state.");
		return false;
	}
	return true;
}

bool SrtlaDock::websocketSetLinkEnabled(std::uint64_t linkId, bool enabled, QString &error)
{
	for (int row = 0; row < links_->rowCount(); ++row) {
		auto *identity = links_->item(row, 1);
		auto *checkbox = links_->item(row, 0);
		if (!identity || !checkbox)
			continue;
		const auto key = identity->data(Qt::UserRole).toString();
		if (srtla_output_link_id(key.toUtf8().constData()) != linkId)
			continue;
		checkbox->setCheckState(enabled ? Qt::Checked : Qt::Unchecked);
		if (selected_[key.toStdString()] != enabled) {
			error = tr("The link could not be changed. The last enabled link cannot be disabled while output is running.");
			return false;
		}
		return true;
	}
	error = tr("Unknown link ID.");
	return false;
}

bool SrtlaDock::websocketSetBitrateControl(bool automatic, int manualBitrateKbps, QString &error)
{
	if (!automatic) {
		error = tr("Manual bitrate is disabled; auto bitrate is always on.");
		return false;
	}
	if (manualBitrateKbps < manualBitrate_->minimum() || manualBitrateKbps > manualBitrate_->maximum()) {
		error = tr("Manual bitrate must be between %1 and %2 kb/s.")
			.arg(manualBitrate_->minimum()).arg(manualBitrate_->maximum());
		return false;
	}
	if (running_ && output_ && srtla_output_set_bitrate_control(output_, automatic, manualBitrateKbps) != 0) {
		error = tr("The selected encoder cannot change bitrate while active.");
		return false;
	}
	const QSignalBlocker manualBlocker(manualBitrate_);
	const QSignalBlocker automaticBlocker(autoBitrate_);
	manualBitrate_->setValue(manualBitrateKbps);
	autoBitrate_->setChecked(automatic);
	manualBitrate_->setDisabled(automatic);
	if (settings_) {
		obs_data_set_bool(settings_, "auto_bitrate", automatic);
		obs_data_set_int(settings_, "bitrate", manualBitrateKbps);
	}
	return true;
}

bool SrtlaDock::websocketSetMaxBitrate(int maxBitrateKbps, QString &error)
{
	if (maxBitrateKbps < maxBitrate_->minimum() || maxBitrateKbps > maxBitrate_->maximum()) {
		error = tr("Maximum bitrate must be between %1 and %2 kb/s.")
			.arg(maxBitrate_->minimum()).arg(maxBitrate_->maximum());
		return false;
	}
	if (running_ && output_ && srtla_output_set_max_bitrate(output_, maxBitrateKbps) != 0) {
		error = tr("The selected encoder cannot change bitrate while active.");
		return false;
	}
	const QSignalBlocker maximumBlocker(maxBitrate_);
	maxBitrate_->setValue(maxBitrateKbps);
	if (settings_)
		obs_data_set_int(settings_, "max_bitrate", maxBitrateKbps);
	return true;
}

void SrtlaDock::loadProfile()
{
	selected_.clear();
	// Server address, stream ID, passphrase, latency and key length come from
	// the build (branding-config.hpp); they are never read from the profile.
	latency_ms_ = PLAYLINK_LATENCY_MS;
	pbkeylen_ = PLAYLINK_PBKEYLEN;
	select_combo_data(encoderSource_, profile_string("EncoderSource", QStringLiteral("streaming")));
	autoBitrate_->setChecked(true); // auto bitrate is always on
	manualBitrate_->setValue(profile_int("Bitrate", 1500));
	int maximum_bitrate = profile_int("MaxBitrate", 6000);
	if (maximum_bitrate == 100000)
		maximum_bitrate = 6000;
	maxBitrate_->setValue(maximum_bitrate);

	const auto enabled_links = profile_string("EnabledLinks").toStdString();
	std::size_t start = 0;
	while (start <= enabled_links.size()) {
		const auto end = enabled_links.find(',', start);
		const auto id = enabled_links.substr(start, end == std::string::npos ? std::string::npos : end - start);
		if (!id.empty())
			selected_[id] = true;
		if (end == std::string::npos)
			break;
		start = end + 1;
	}
}

bool SrtlaDock::saveProfile()
{
	auto *config = profile_config();
	if (!config)
		return false;
	// Remove anything a previous version may have stored about the server.
	config_set_string(config, config_section, "Url", "");
	config_set_string(config, config_section, "StreamId", "");
	config_set_string(config, config_section, "PassphraseSecret", "");
	config_set_string(config, config_section, "PassphraseDpapi", "");
	config_set_int(config, config_section, "LatencyMs", latency_ms_);
	config_set_int(config, config_section, "Pbkeylen", pbkeylen_);
	config_set_string(config, config_section, "EncoderSource", encoderSource_->currentData().toString().toUtf8().constData());
	config_set_bool(config, config_section, "AutoBitrate", autoBitrate_->isChecked());
	config_set_int(config, config_section, "Bitrate", manualBitrate_->value());
	config_set_int(config, config_section, "MaxBitrate", maxBitrate_->value());
	save_profile_config();
	return true;
}

void SrtlaDock::reloadProfile()
{
	stopOutput();
	if (output_) {
		obs_output_release(output_);
		output_ = nullptr;
	}
	if (settings_) {
		obs_data_release(settings_);
		settings_ = nullptr;
	}
	loadProfile();
	refreshAdapters();
}

bool SrtlaDock::sharesEncoderWith(obs_output_t *other) const
{
	if (!output_ || !other || output_ == other)
		return false;
	const auto *video = obs_output_get_video_encoder(output_);
	const auto *other_video = obs_output_get_video_encoder(other);
	if (video && video == other_video)
		return true;
	const auto *audio = obs_output_get_audio_encoder(output_, 0);
	const auto *other_audio = obs_output_get_audio_encoder(other, 0);
	return audio && audio == other_audio;
}

static void srtla_dock_on_output_stop(void *param, calldata_t *cd);

void SrtlaDock::stopOutput()
{
	if (startInFlight_) {
		// The output is still being started on the worker thread; stop as
		// soon as that attempt finishes (see onStartFinished).
		cancelStart_ = true;
		return;
	}
	running_ = false;
	if (output_) {
		if (auto *stop_handler = obs_output_get_signal_handler(output_))
			signal_handler_disconnect(stop_handler, "stop", srtla_dock_on_output_stop, this);
	}
	if (output_ && obs_output_active(output_))
		obs_output_stop(output_);
	// Profile-bound OBS objects must not survive a profile transition (or be
	// reused after a failed start).  Releasing the output also waits for OBS's
	// asynchronous encoder-capture teardown before a new profile is loaded.
	if (output_) {
		obs_output_release(output_);
		output_ = nullptr;
	}
	if (settings_) {
		obs_data_release(settings_);
		settings_ = nullptr;
	}
	if (startStop_) startStop_->setText(tr("Start"));
	if (state_) state_->setText(tr("Idle"));
	for (size_t index = 0; index < metricValues_.size(); ++index) {
		metricValues_[index]->setText(QStringLiteral("--"));
		metricSparklines_[index]->setHistory({});
		metricHistory_[index].clear();
	}
	linkHistory_.clear();
	for (auto &totals : totalHistory_)
		totals.clear();
	updateSimpleChart();
	updateOverviewSparklines();
	updateHistoryPanel();
}

void SrtlaDock::refreshAdapters()
{
	const auto adapters = NetworkMonitor().enumerate();
	bool topologyChanged = links_->rowCount() != static_cast<int>(adapters.size());
	if (!topologyChanged) {
		for (int row = 0; row < links_->rowCount(); ++row) {
			const auto *identity = links_->item(row, 1);
			if (!identity || !links_->item(row, 0) || !links_->item(row, 2) ||
			    identity->data(Qt::UserRole).toString().toStdString() != adapters[static_cast<size_t>(row)].id) {
				topologyChanged = true;
				break;
			}
		}
	}

	if (!topologyChanged) {
		bool visibilityChanged = false;
		bool historyTitleChanged = false;
		{
			QSignalBlocker blocker(links_);
			for (int row = 0; row < links_->rowCount(); ++row) {
				const auto &adapter = adapters[static_cast<size_t>(row)];
				const auto selection = selected_.try_emplace(adapter.id, adapter.enabled).first;
				auto *use = links_->item(row, 0);
				const auto desiredCheckState = selection->second ? Qt::Checked : Qt::Unchecked;
				if (use && use->checkState() != desiredCheckState) {
					use->setCheckState(desiredCheckState);
					visibilityChanged = true;
				}
				auto *identity = links_->item(row, 1);
				const QString label = QString::fromStdString(adapter.label + " / " + adapter.address);
				if (identity && identity->text() != label) {
					identity->setText(label);
					identity->setToolTip(label);
					if (identity->data(Qt::UserRole).toString().toStdString() == selectedLinkKey_)
						historyTitleChanged = true;
				}
				if (auto *state = links_->item(row, 2))
					state->setText(link_state_label(adapter.operational ? QStringLiteral("Ready") : QStringLiteral("Offline")));
			}
		}
		if (visibilityChanged)
			applyAdapterVisibility();
		else if (historyTitleChanged)
			updateHistoryPanel();
		if (output_ && running_)
			srtla_output_update_adapters(output_);
		return;
	}

	const int verticalScrollPosition = links_->verticalScrollBar()->value();
	const int horizontalScrollPosition = links_->horizontalScrollBar()->value();
	{
		QSignalBlocker blocker(links_);
		links_->setRowCount(static_cast<int>(adapters.size()));
		for (int row = 0; row < links_->rowCount(); ++row) {
			const auto &adapter = adapters[static_cast<size_t>(row)];
			const auto selection = selected_.try_emplace(adapter.id, adapter.enabled).first;
			const bool enabled = selection->second;
			auto *use = new QTableWidgetItem();
			use->setCheckState(enabled ? Qt::Checked : Qt::Unchecked);
			links_->setItem(row, 0, use);
			auto *identity = new QTableWidgetItem(QString::fromStdString(adapter.label + " / " + adapter.address));
			identity->setData(Qt::UserRole, QString::fromStdString(adapter.id));
			identity->setToolTip(QString::fromStdString(adapter.label + " / " + adapter.address));
			links_->setItem(row, 1, identity);
			auto *state = new QTableWidgetItem(link_state_label(adapter.operational ? QStringLiteral("Ready") : QStringLiteral("Offline")));
			links_->setItem(row, 2, state);
			auto &history = linkHistory_[adapter.id];
			set_telemetry_cell(links_, row, 3, QStringLiteral("--"), history[0], {}, historyWindowSeconds_);
			for (int column = 4; column < 9; ++column)
				set_telemetry_cell(links_, row, column, QStringLiteral("--"), history[static_cast<size_t>(column - 3)], {}, historyWindowSeconds_);
			links_->setRowHeight(row, 46);
		}
		applyAdapterVisibility();
		int selectedRow = -1;
		int firstSelectedRow = -1;
		for (int row = 0; row < links_->rowCount(); ++row) {
			auto *identity = links_->item(row, 1);
			if (!identity)
				continue;
			const bool selected = links_->item(row, 0)->checkState() == Qt::Checked;
			if (selected && firstSelectedRow < 0)
				firstSelectedRow = row;
			if (identity->data(Qt::UserRole).toString().toStdString() == selectedLinkKey_ && !links_->isRowHidden(row))
				selectedRow = row;
		}
		if (selectedRow < 0)
			selectedRow = firstSelectedRow;
		if (selectedRow < 0 && links_->rowCount() > 0)
			selectedRow = 0;
		if (selectedRow >= 0) {
			links_->setCurrentCell(selectedRow, 1);
			links_->selectRow(selectedRow);
			if (const auto *identity = links_->item(selectedRow, 1))
				selectedLinkKey_ = identity->data(Qt::UserRole).toString().toStdString();
		} else {
			selectedLinkKey_.clear();
		}
		if (output_ && running_)
			srtla_output_update_adapters(output_);
		updateHistoryPanel();
	}
	QTimer::singleShot(0, links_, [this, verticalScrollPosition, horizontalScrollPosition] {
		links_->verticalScrollBar()->setValue(verticalScrollPosition);
		links_->horizontalScrollBar()->setValue(horizontalScrollPosition);
	});
}

void SrtlaDock::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	arrangeOverview();
}

void SrtlaDock::arrangeOverview()
{
	if (!overviewLayout_)
		return;
	// Visible tiles: ABR (0), Send queue (2), Video (3). The rest stay hidden.
	const int columns = 3;
	int position = 0;
	for (size_t index = 0; index < metricTiles_.size(); ++index) {
		auto *tile = metricTiles_[index];
		if (!tile)
			continue;
		overviewLayout_->removeWidget(tile);
		if (index == 1 || index == 4 || index == 5) {
			tile->setVisible(false);
			continue;
		}
		overviewLayout_->addWidget(tile, position / columns, position % columns);
		tile->setVisible(true);
		++position;
	}
	for (int column = 0; column < columns; ++column)
		overviewLayout_->setColumnStretch(column, 1);
}

void SrtlaDock::applyAdapterVisibility()
{
	if (!links_ || !showAllAdapters_)
		return;
	int selectedCount = 0;
	for (int row = 0; row < links_->rowCount(); ++row) {
		const auto *use = links_->item(row, 0);
		if (use && use->checkState() == Qt::Checked)
			++selectedCount;
	}
	const bool showAll = showAllAdapters_->isChecked() || selectedCount == 0;
	int visibleCount = 0;
	{
		QSignalBlocker blocker(links_);
		for (int row = 0; row < links_->rowCount(); ++row) {
			const auto *use = links_->item(row, 0);
			const bool selected = use && use->checkState() == Qt::Checked;
			const bool visible = showAll || selected;
			links_->setRowHidden(row, !visible);
			if (visible)
				++visibleCount;
		}
	}
	adapterCount_->setText(selectedCount == 0 ? QStringLiteral("\u00b7 \u0644\u0627 \u064a\u0648\u062c\u062f \u0645\u062d\u0648\u0644 \u0645\u062d\u062f\u062f") : QStringLiteral("\u00b7 %1 \u0645\u062d\u062f\u062f").arg(selectedCount)); // "· لا يوجد محول محدد" / "· N محدد"
	showAllAdapters_->setText(QStringLiteral("\u0639\u0631\u0636 \u0643\u0644 \u0627\u0644\u0645\u062d\u0648\u0644\u0627\u062a (%1)").arg(links_->rowCount())); // عرض كل المحولات (N)
	const int headerHeight = links_->horizontalHeader()->height();
	const int rowHeight = links_->verticalHeader()->defaultSectionSize();
	links_->setMaximumHeight(headerHeight + visibleCount * rowHeight + 2 * links_->frameWidth() + 8);
	links_->setMinimumHeight(headerHeight + 2 * links_->frameWidth() + 8);
	if (trendHint_)
		trendHint_->setText(tr("Inline trends · %1 min").arg(historyWindowSeconds_ / 60));

	int currentRow = links_->currentRow();
	if (currentRow < 0 || links_->isRowHidden(currentRow)) {
		currentRow = -1;
		for (int row = 0; row < links_->rowCount(); ++row) {
			if (!links_->isRowHidden(row)) {
				currentRow = row;
				break;
			}
		}
		if (currentRow >= 0) {
			QSignalBlocker blocker(links_);
			links_->setCurrentCell(currentRow, 1);
			links_->selectRow(currentRow);
		}
	}
	if (currentRow >= 0) {
		if (const auto *identity = links_->item(currentRow, 1))
			selectedLinkKey_ = identity->data(Qt::UserRole).toString().toStdString();
	}
	updateHistoryPanel();
}

void SrtlaDock::updateOverviewSparklines()
{
	if (!metricSparklines_[0])
		return;
	const int windowSeconds = std::max(1, historyWindowSeconds_);
	const QString minutes = QString::number(windowSeconds / 60);
	if (overviewTitle_)
		overviewTitle_->setText(QStringLiteral("\u0625\u062d\u0635\u0627\u0626\u064a\u0627\u062a \u0627\u0644\u0645\u062e\u0631\u062c \u062e\u0644\u0627\u0644 %1 \u062f\u0642\u064a\u0642\u0629").arg(minutes)); // إحصائيات المخرج خلال N دقيقة
	for (size_t index = 0; index < metricHistory_.size(); ++index) {
		const auto values = history_tail(metricHistory_[index], windowSeconds);
		if (index == 0 || index == 5)
			metricSparklines_[index]->setHistory(values, {}, true, windowSeconds);
		else if (index == 3)
			metricSparklines_[index]->setHistory(values, history_tail(metricHistory_[4], windowSeconds), false, windowSeconds);
		else
			metricSparklines_[index]->setHistory(values, {}, false, windowSeconds);
	}
}

void SrtlaDock::updateHistoryPanel()
{
	if (!historyTitle_ || !historyCharts_[0])
		return;
	QString adapterName = tr("No adapter selected");
	auto found = linkHistory_.find(selectedLinkKey_);
	if (!selectedLinkKey_.empty() && links_) {
		for (int row = 0; row < links_->rowCount(); ++row) {
			const auto *identity = links_->item(row, 1);
			if (identity && identity->data(Qt::UserRole).toString().toStdString() == selectedLinkKey_) {
				adapterName = identity->text();
				break;
			}
		}
	}
	historyTitle_->setText(tr("%1 · history").arg(adapterName));
	const auto noHistory = std::array<std::deque<double>, 6>{};
	const auto &history = found == linkHistory_.end() ? noHistory : found->second;
	if (history[3].empty() || history[4].empty() || history[5].empty()) {
		historyNow_->setLayoutDirection(Qt::LeftToRight);
		historyNow_->setText(tr("No history yet · start output to collect link telemetry"));
	} else {
		historyNow_->setLayoutDirection(Qt::RightToLeft);
		historyNow_->setText(format_now_line(history[3].back(), history[4].back(), history[5].back()));
	}
	const std::vector<HistoryChartWidget::Series> bandwidth = {
		{tr("Offered"), history_tail(history[3], historyWindowSeconds_), QColor(184, 196, 216), Qt::SolidLine},
		{tr("Delivered"), history_tail(history[4], historyWindowSeconds_), QColor(111, 199, 164), Qt::SolidLine},
		{tr("CC target"), history_tail(history[5], historyWindowSeconds_), QColor(225, 173, 82), Qt::DashLine}};
	const std::vector<HistoryChartWidget::Series> rtt = {
		{tr("RTT"), history_tail(history[1], historyWindowSeconds_), QColor(130, 185, 255), Qt::SolidLine}};
	const std::vector<HistoryChartWidget::Series> nak = {
		{tr("NAK rate"), history_tail(history[2], historyWindowSeconds_), QColor(199, 146, 234), Qt::SolidLine}};
	historyCharts_[0]->setSeries(bandwidth, historyWindowSeconds_);
	historyCharts_[1]->setSeries(rtt, historyWindowSeconds_);
	historyCharts_[2]->setSeries(nak, historyWindowSeconds_);
}

void SrtlaDock::updateSimpleChart()
{
	if (!simpleChart_)
		return;
	constexpr int windowSeconds = 60;
	const std::vector<HistoryChartWidget::Series> series = {
		{tr("Offered"), history_tail(totalHistory_[0], windowSeconds), QColor(184, 196, 216), Qt::SolidLine},
		{tr("Delivered"), history_tail(totalHistory_[1], windowSeconds), QColor(111, 199, 164), Qt::SolidLine},
		{tr("CC target"), history_tail(totalHistory_[2], windowSeconds), QColor(225, 173, 82), Qt::DashLine}};
	simpleChart_->setSeries(series, windowSeconds);
	if (simpleNow_) {
		const auto latest = [this](std::size_t index) {
			return totalHistory_[index].empty() ? 0.0 : totalHistory_[index].back();
		};
		simpleNow_->setText(format_now_line(latest(0), latest(1), latest(2)));
	}
}

bool SrtlaDock::scheduleAutoRetry(const QString &detail)
{
	// Only retry failures that happened before the stream ever went live and
	// that look like a slow or lost first handshake (never configuration errors).
	if (autoRetriesLeft_ <= 0 || wentLive_)
		return false;
	const QString lower = detail.toLower();
	const bool transient = lower.contains(QStringLiteral("timed out")) ||
			       lower.contains(QStringLiteral("did not respond")) ||
			       lower.contains(QStringLiteral("connection setup failure")) ||
			       lower.contains(QStringLiteral("connection failed")) ||
			       lower.contains(QStringLiteral("unreachable"));
	if (!transient)
		return false;
	--autoRetriesLeft_;
	retryPending_ = true;
	startStop_->setText(tr("Stop"));
	state_->setText(tr("Starting"));
	state_->setToolTip(QString());
	QTimer::singleShot(1500, this, [this] {
		if (!retryPending_)
			return;
		retryPending_ = false;
		retrying_ = true;
		toggleOutput();
		retrying_ = false;
		syncSimpleView();
	});
	return true;
}

void SrtlaDock::showSimplePage()
{
	advancedUnlocked_ = false;
	stack_->setCurrentIndex(0);
}

void SrtlaDock::showAdvancedPage()
{
	const QString pin = QString::fromUtf8(PLAYLINK_ADVANCED_PIN);
	if (!pin.isEmpty() && !advancedUnlocked_) {
		bool accepted = false;
		const QString entered = QInputDialog::getText(this, tr("Advanced settings"), tr("Enter PIN"),
							      QLineEdit::Password, QString(), &accepted);
		if (!accepted)
			return;
		if (entered != pin) {
			QMessageBox::warning(this, tr("Advanced settings"), tr("Incorrect PIN."));
			return;
		}
		advancedUnlocked_ = true;
	}
	stack_->setCurrentIndex(1);
}

void SrtlaDock::syncSimpleView()
{
	if (!simpleStatus_ || !simpleDetail_ || !simpleStart_ || !state_ || !startStop_)
		return;
	const QString raw = state_->text();
	QString label;
	QString detail;
	QString color = QStringLiteral("#8a8f98");
	const bool busy = running_ || retryPending_ || startInFlight_;
	const bool engineFlag = running_ && raw == QStringLiteral("Error");
	const bool delivering = !totalHistory_[1].empty() && totalHistory_[1].back() > 0.0;
	if (raw.startsWith(QStringLiteral("Error")) && !engineFlag) {
		// The stream is not running: a start failure or the output stopped.
		label = tr("Connection problem");
		color = QStringLiteral("#d64545");
		detail = raw.mid(raw.indexOf(QLatin1Char(':')) + 1).trimmed();
	} else if (!busy) {
		label = tr("Ready");
	} else if (retryPending_) {
		label = tr("Connecting…");
		color = QStringLiteral("#d49a2a");
	} else if (raw == QStringLiteral("Live") || (engineFlag && delivering)) {
		// The engine keeps an old error flagged while data is still flowing.
		label = tr("Live");
		color = QStringLiteral("#2e9e6b");
		detail = tr("Networks: %1").arg(metricValues_[5]->text());
	} else if (raw == QStringLiteral("Starting")) {
		label = tr("Connecting…");
		color = QStringLiteral("#d49a2a");
	} else if (raw == QStringLiteral("Reconnecting") || engineFlag) {
		label = tr("Reconnecting…");
		color = QStringLiteral("#d49a2a");
	} else if (raw == QStringLiteral("Waiting for network")) {
		label = tr("Waiting for network");
		color = QStringLiteral("#d49a2a");
	} else {
		label = raw;
		color = QStringLiteral("#d49a2a");
	}
	simpleStatus_->setTextFormat(Qt::PlainText);
	simpleStatus_->setText(label);
	simpleStatus_->setStyleSheet(QStringLiteral("color: %1;").arg(color));
	// Same green for "Live" in the advanced page's status label.
	state_->setStyleSheet(color == QStringLiteral("#2e9e6b") ? QStringLiteral("font-weight: 600; color: #2e9e6b;")
								  : QStringLiteral("font-weight: 600;"));
	simpleDetail_->setText(detail);
	simpleDetail_->setVisible(!detail.isEmpty());
	simpleStart_->setText(startStop_->text());
	simpleStart_->setEnabled(!(startInFlight_ && cancelStart_));
	// Green while idle (Start), red while streaming (Stop).
	const QString buttonColor = busy ? QStringLiteral("#d64545") : QStringLiteral("#2e9e6b");
	const QString buttonHover = busy ? QStringLiteral("#e05a5a") : QStringLiteral("#38b27c");
	simpleStart_->setStyleSheet(QStringLiteral("QPushButton { background-color: %1; color: white; border: none; "
						   "border-radius: 6px; padding: 8px 16px; }"
						   "QPushButton:hover { background-color: %2; }"
						   "QPushButton:pressed { background-color: %1; }")
					    .arg(buttonColor, buttonHover));
}

void SrtlaDock::saveSelectedLinks()
{
	std::string enabled_links;
	for (const auto &[id, enabled] : selected_) {
		if (!enabled)
			continue;
		if (!enabled_links.empty())
			enabled_links += ',';
		enabled_links += id;
	}
	auto *config = profile_config();
	if (!config)
		return;
	config_set_string(config, config_section, "EnabledLinks", enabled_links.c_str());
	save_profile_config();
}

static void srtla_dock_on_output_stop(void *param, calldata_t *cd)
{
	// Runs on an OBS worker thread: only copy data and queue to the UI thread.
	auto *dock = static_cast<SrtlaDock *>(param);
	auto *output = static_cast<obs_output_t *>(calldata_ptr(cd, "output"));
	const int code = static_cast<int>(calldata_int(cd, "code"));
	const char *last_error = output ? obs_output_get_last_error(output) : nullptr;
	const QString error = last_error ? QString::fromUtf8(last_error) : QString();
	if (!dock)
		return;
	QMetaObject::invokeMethod(dock, [dock, output, code, error] { dock->onOutputStopped(output, code, error); },
				  Qt::QueuedConnection);
}

void SrtlaDock::onOutputStopped(struct obs_output *output, int code, const QString &error)
{
	// Ignore stale stop signals (user pressed Stop, or the output was recreated).
	if (!running_ || !output_ || output != output_)
		return;
	QString detail = error;
	if (detail.isEmpty() && code != OBS_OUTPUT_SUCCESS)
		detail = tr("output stopped unexpectedly (code %1)").arg(code);
	stopOutput();
	if (!detail.isEmpty() && scheduleAutoRetry(detail)) {
		syncSimpleView();
		return;
	}
	if (state_ && !detail.isEmpty()) {
		state_->setText(tr("Error: %1").arg(visible_text(detail)));
		state_->setToolTip(visible_text(detail));
	}
	syncSimpleView();
}

void SrtlaDock::toggleOutput()
{
	if (retryPending_) {
		// Stop pressed while waiting for an automatic retry: cancel it.
		retryPending_ = false;
		autoRetriesLeft_ = 0;
		startStop_->setText(tr("Start"));
		state_->setText(tr("Idle"));
		return;
	}
	if (startInFlight_) {
		// Stop pressed while connecting: cancel when the attempt returns.
		cancelStart_ = true;
		autoRetriesLeft_ = 0;
		state_->setText(tr("Stopping"));
		syncSimpleView();
		return;
	}
	if (running_) {
		autoRetriesLeft_ = 0;
		stopOutput();
		return;
	}
	if (!retrying_)
		autoRetriesLeft_ = 2;
	wentLive_ = false;

	const std::string server_url = PLAYLINK_SERVER_URL;
	const std::string server_passphrase = PLAYLINK_PASSPHRASE;
	if (server_url.empty() ||
	    (!server_passphrase.empty() && (server_passphrase.size() < 10 || server_passphrase.size() > 79))) {
		state_->setText(tr("Error: this build has no valid server configuration"));
		return;
	}
	if (!settings_)
		settings_ = obs_data_create();

	const QString encoder_source = encoderSource_->currentData().toString();
	bool custom_encoder = false; // true only for dedicated encoders built from OBS settings
	int audio_bitrate_kbps = 128;
	obs_output_t *source_output = nullptr;
	obs_encoder_t *video_encoder = nullptr;
	obs_encoder_t *audio_encoder = nullptr;

	if (!custom_encoder) {
		source_output = get_encoder_source_output(encoder_source);
		if (!source_output) {
			// OBS has not created its stream output yet (it only does so the
			// first time it streams): build the same encoders from OBS's
			// saved Output settings instead.
			if (encoder_source == QStringLiteral("streaming") &&
			    create_encoders_from_obs_streaming_settings(&video_encoder, &audio_encoder, &audio_bitrate_kbps)) {
				custom_encoder = true; // dedicated encoders owned by this output
			} else {
				state_->setText(tr("Error: selected OBS output unavailable (use Advanced output mode)"));
				return;
			}
		} else {
			if (obs_output_active(source_output)) {
				obs_output_release(source_output);
				state_->setText(tr("Error: stop the selected OBS output first"));
				return;
			}
			video_encoder = obs_output_get_video_encoder(source_output);
			audio_encoder = obs_output_get_audio_encoder(source_output, 0);
		}
	}

	if (!video_encoder || !is_supported_video_codec(obs_encoder_get_codec(video_encoder))) {
		if (custom_encoder && video_encoder)
			obs_encoder_release(video_encoder);
		if (custom_encoder && audio_encoder)
			obs_encoder_release(audio_encoder);
		if (source_output)
			obs_output_release(source_output);
		state_->setText(tr("Error: selected video encoder is not supported"));
		return;
	}
	if (audio_encoder && !is_supported_audio_codec(obs_encoder_get_codec(audio_encoder))) {
		if (custom_encoder)
			obs_encoder_release(video_encoder);
		if (custom_encoder)
			obs_encoder_release(audio_encoder);
		if (source_output)
			obs_output_release(source_output);
		state_->setText(tr("Error: selected audio encoder is not supported"));
		return;
	}

	(void)saveProfile();
	obs_data_set_string(settings_, "url", server_url.c_str());
	obs_data_set_string(settings_, "stream_id", PLAYLINK_STREAM_ID);
	obs_data_set_string(settings_, "passphrase_dpapi", "");
	obs_data_set_string(settings_, "passphrase_secret", server_passphrase.c_str());
	obs_data_set_string(settings_, "passphrase", "");
	std::string enabled_links;
	for (const auto &[id, enabled] : selected_) {
		if (enabled) {
			if (!enabled_links.empty())
				enabled_links += ',';
			enabled_links += id;
		}
	}
	obs_data_set_string(settings_, "enabled_links", enabled_links.c_str());
	obs_data_set_bool(settings_, "auto_bitrate", autoBitrate_->isChecked());
	obs_data_set_int(settings_, "bitrate", manualBitrate_->value());
	obs_data_set_int(settings_, "min_bitrate", 500);
	obs_data_set_int(settings_, "max_bitrate", maxBitrate_->value());
	obs_data_set_int(settings_, "audio_bitrate", audio_bitrate_kbps);
	obs_data_set_int(settings_, "latency_ms", latency_ms_);
	obs_data_set_int(settings_, "pbkeylen", pbkeylen_);
	obs_data_set_string(settings_, "scheduler", "enhanced");
	obs_data_set_string(settings_, "encoder_source", encoder_source.toUtf8().constData());
	obs_data_set_string(settings_, "encoder_mode", custom_encoder ? "dedicated" : "shared");
	obs_data_set_string(settings_, "video_codec", obs_encoder_get_codec(video_encoder));
	if (audio_encoder)
		obs_data_set_string(settings_, "audio_codec", obs_encoder_get_codec(audio_encoder));

	if (!output_)
		output_ = obs_output_create("srtla_output", PLAYLINK_APP_NAME, settings_, nullptr);
	if (!output_) {
		if (custom_encoder)
			obs_encoder_release(video_encoder);
		if (custom_encoder && audio_encoder)
			obs_encoder_release(audio_encoder);
		if (source_output)
			obs_output_release(source_output);
		state_->setText(tr("Error: OBS output unavailable"));
		return;
	}
	if (auto *stop_handler = obs_output_get_signal_handler(output_)) {
		signal_handler_disconnect(stop_handler, "stop", srtla_dock_on_output_stop, this);
		signal_handler_connect(stop_handler, "stop", srtla_dock_on_output_stop, this);
	}
	obs_output_set_video_encoder(output_, video_encoder);
	obs_output_set_audio_encoder(output_, audio_encoder, 0);
	if (custom_encoder)
		obs_encoder_release(video_encoder);
	if (custom_encoder && audio_encoder)
		obs_encoder_release(audio_encoder);
	if (source_output)
		obs_output_release(source_output);
	obs_output_update(output_, settings_);
	// obs_output_start() blocks until the server answers (up to 15 s). Calling
	// it on the UI thread froze OBS, so it runs on a worker thread and the
	// result comes back through onStartFinished().
	startInFlight_ = true;
	cancelStart_ = false;
	startStop_->setText(tr("Stop"));
	state_->setText(tr("Starting"));
	state_->setToolTip(QString());
	auto *starting_output = output_;
	startThread_ = std::thread([this, starting_output] {
		const bool started = obs_output_start(starting_output);
		QMetaObject::invokeMethod(
			this, [this, started] { onStartFinished(started); }, Qt::QueuedConnection);
	});
	syncSimpleView();
}

void SrtlaDock::onStartFinished(bool started)
{
	if (startThread_.joinable())
		startThread_.join();
	startInFlight_ = false;
	if (cancelStart_) {
		// The user pressed Stop while connecting.
		cancelStart_ = false;
		stopOutput();
		syncSimpleView();
		return;
	}
	if (!output_) {
		syncSimpleView();
		return;
	}
	if (!started || !obs_output_active(output_)) {
		const char *error = obs_output_get_last_error(output_);
		const QString detail = error && *error ? QString::fromUtf8(error) : tr("output start failed");
		// A failed start must release the output and its encoder references.
		// Keep the diagnostic visible after stopOutput resets the dock state.
		stopOutput();
		if (scheduleAutoRetry(detail)) {
			syncSimpleView();
			return;
		}
		state_->setText(tr("Error: %1").arg(visible_text(detail)));
		state_->setToolTip(visible_text(detail));
		syncSimpleView();
		return;
	}
	running_ = true;
	startStop_->setText(tr("Stop"));
	state_->setText(tr("Starting"));
	syncSimpleView();
}

void SrtlaDock::refreshStatus()
{
	if (!running_ || !output_)
		return;
	const auto required = srtla_output_copy_stats_json(output_, nullptr, 0);
	if (required == 0)
		return;
	QByteArray buffer(static_cast<qsizetype>(required), '\0');
	const auto actual = srtla_output_copy_stats_json(output_, buffer.data(), required);
	// Statistics can change between the size query and the copy. A larger
	// document was truncated, so wait for the next refresh rather than parse it.
	if (actual == 0 || actual > required)
		return;
	QJsonParseError parse_error{};
	const auto document = srtla::parse_stats_json(buffer, actual, &parse_error);
	if (parse_error.error != QJsonParseError::NoError || !document.isObject())
		return;
	const auto root = document.object();
	const auto links = root.value(QStringLiteral("links")).toArray();
	int active = 0;
	quint64 ccTarget = 0;
	quint64 offered = 0;
	quint64 delivered = 0;
	const auto appendMetric = [this](size_t index, double value) {
		append_sample(metricHistory_[index], value);
	};
	for (const auto &value : links) {
		const auto link = value.toObject();
		if (link.value(QStringLiteral("payload_eligible")).toBool()) {
			++active;
			ccTarget += link.value(QStringLiteral("target_bps")).toInteger();
		}
		offered += link.value(QStringLiteral("used_bps")).toInteger();
		delivered += link.value(QStringLiteral("delivered_bps")).toInteger();
		const auto id = link.value(QStringLiteral("id")).toVariant().toString();
		for (int row = 0; row < links_->rowCount(); ++row) {
			auto *identity = links_->item(row, 1);
			if (!identity || QString::number(static_cast<qulonglong>(srtla_output_link_id(identity->data(Qt::UserRole).toString().toUtf8().constData()))) != id)
				continue;
			links_->item(row, 2)->setText(link_state_label(link.value(QStringLiteral("state")).toString()));
			auto &history = linkHistory_[identity->data(Qt::UserRole).toString().toStdString()];
			const auto quality = link.value(QStringLiteral("quality_percent")).toInt();
			const auto rttMs = link.value(QStringLiteral("rtt_ms")).toInt();
			const auto nakRate = link.value(QStringLiteral("loss_permille")).toInt() / 10.0;
			const auto linkOffered = link.value(QStringLiteral("used_bps")).toInteger();
			const auto linkDelivered = link.value(QStringLiteral("delivered_bps")).toInteger();
			const auto target = link.value(QStringLiteral("target_bps")).toInteger();
			append_sample(history[0], quality);
			append_sample(history[1], rttMs);
			append_sample(history[2], nakRate);
			append_sample(history[3], static_cast<double>(linkOffered) / 1000000.0);
			append_sample(history[4], static_cast<double>(linkDelivered) / 1000000.0);
			append_sample(history[5], static_cast<double>(target) / 1000000.0);
			set_telemetry_cell(links_, row, 3, QString::number(quality), history[0], {}, historyWindowSeconds_);
			set_telemetry_cell(links_, row, 4, QString::number(rttMs), history[1], {}, historyWindowSeconds_);
			set_telemetry_cell(links_, row, 5, QString::number(nakRate, 'f', 1), history[2], {}, historyWindowSeconds_);
			set_telemetry_cell(links_, row, 6, QString::number(static_cast<double>(linkOffered) / 1000000.0, 'f', 1), history[3], {}, historyWindowSeconds_);
			set_telemetry_cell(links_, row, 7, QString::number(static_cast<double>(linkDelivered) / 1000000.0, 'f', 1), history[4], {}, historyWindowSeconds_);
			set_telemetry_cell(links_, row, 8, QString::number(static_cast<double>(target) / 1000000.0, 'f', 1), history[5], {}, historyWindowSeconds_);
			identity->setToolTip(tr("CC: %1 | stall events: %2 | NAK: %3 | scheduler eligibility: %4 | reason: %5")
				.arg(link.value(QStringLiteral("cc_state")).toString())
				.arg(link.value(QStringLiteral("stall_gate_events")).toInteger())
				.arg(link.value(QStringLiteral("nak_count")).toInteger())
				.arg(link.value(QStringLiteral("payload_eligible")).toBool() ? tr("eligible") : tr("excluded"))
				.arg(link.value(QStringLiteral("exclusion_reason")).toString()));
			break;
		}
	}
	const auto linkCapacity = root.value(QStringLiteral("link_capacity_bps")).toInteger(ccTarget);
	const auto srtRaw = root.value(QStringLiteral("srt_bandwidth_bps")).toInteger();
	const auto abrState = root.value(QStringLiteral("abr_state")).toString();
	const bool srtReady = root.value(QStringLiteral("srt_stats_ready")).toBool();
	const double rttValue = srtReady ? static_cast<double>(root.value(QStringLiteral("srt_rtt_ms")).toInteger()) :
		std::numeric_limits<double>::quiet_NaN();
	const double queueValue = srtReady ? static_cast<double>(root.value(QStringLiteral("srt_send_buffer_ms")).toInteger()) :
		std::numeric_limits<double>::quiet_NaN();
	const double videoValue = static_cast<double>(root.value(QStringLiteral("current_video_bps")).toInteger()) / 1000000.0;
	const double targetValue = static_cast<double>(root.value(QStringLiteral("recommended_video_bps")).toInteger()) / 1000000.0;
	appendMetric(0, abr_sparkline_level(abrState));
	appendMetric(1, rttValue);
	appendMetric(2, queueValue);
	appendMetric(3, videoValue);
	appendMetric(4, targetValue);
	appendMetric(5, active);
	append_sample(totalHistory_[0], static_cast<double>(offered) / 1000000.0);
	append_sample(totalHistory_[1], static_cast<double>(delivered) / 1000000.0);
	append_sample(totalHistory_[2], static_cast<double>(ccTarget) / 1000000.0);
	updateSimpleChart();
	metricValues_[0]->setText(abr_sparkline_label(abrState));
	metricValues_[0]->setToolTip(visible_text(abrState));
	metricValues_[1]->setText(srtReady ? QStringLiteral("%1 / %2").arg(root.value(QStringLiteral("srt_rtt_ms")).toInteger()).arg(root.value(QStringLiteral("srt_latency_ms")).toInteger()) : QStringLiteral("--"));
	metricValues_[1]->setToolTip(tr("Measured RTT / configured latency, in milliseconds"));
	metricValues_[2]->setText(srtReady ? tr("%1 pkt · %2 ms").arg(root.value(QStringLiteral("srt_send_buffer_packets")).toInteger()).arg(root.value(QStringLiteral("srt_send_buffer_ms")).toInteger()) : QStringLiteral("--"));
	metricValues_[2]->setToolTip(tr("Current send queue: packet count and time"));
	metricValues_[3]->setText(QStringLiteral("%1 Mb/s").arg(videoValue, 0, 'f', 1));
	metricValues_[4]->setText(QStringLiteral("%1 Mb/s").arg(targetValue, 0, 'f', 1));
	metricValues_[5]->setText(tr("%1 / %2").arg(active).arg(links.size()));
	metricValues_[5]->setToolTip(tr("Active network paths / all configured paths"));
	updateOverviewSparklines();
	metricSparklines_[0]->setToolTip(tr("Queue thresholds L/H/S: %1/%2/%3 packets | RTT grow below: %4 ms | RTT reduce above: %5 ms | estimate: %6 kb/s | send: %7 kb/s | link capacity: %8 kb/s | offered: %9 kb/s | delivered: %10 kb/s | retransmissions: %11% | sender loss: %12 | dropped: %13 bytes")
		.arg(root.value(QStringLiteral("abr_queue_light_packets")).toInteger())
		.arg(root.value(QStringLiteral("abr_queue_heavy_packets")).toInteger())
		.arg(root.value(QStringLiteral("abr_queue_severe_packets")).toInteger())
		.arg(root.value(QStringLiteral("abr_rtt_increase_below_ms")).toInteger())
		.arg(root.value(QStringLiteral("abr_rtt_decrease_above_ms")).toInteger())
		.arg(srtRaw / 1000)
		.arg(root.value(QStringLiteral("srt_send_rate_bps")).toInteger() / 1000)
		.arg(linkCapacity / 1000)
		.arg(offered / 1000)
		.arg(delivered / 1000)
		.arg(root.value(QStringLiteral("srt_retransmit_permille")).toInteger() / 10.0, 0, 'f', 1)
		.arg(root.value(QStringLiteral("srt_sender_loss_packets")).toInteger())
		.arg(root.value(QStringLiteral("srt_dropped_bytes")).toInteger()));
	const auto state = root.value(QStringLiteral("state")).toString(active > 0 ? tr("Live") : tr("Waiting for network"));
	state_->setText(visible_text(state));
	state_->setStyleSheet(state == QStringLiteral("Live") ? QStringLiteral("font-weight: 600; color: #2e9e6b;")
							      : QStringLiteral("font-weight: 600;"));
	if (state == QStringLiteral("Live"))
		wentLive_ = true;
	const auto error = root.value(QStringLiteral("error")).toString();
	state_->setToolTip(visible_text(error));
	updateHistoryPanel();
	const auto vendorStatus = websocketStatusJson();
	if (!vendorStatus.isEmpty())
		srtla_websocket_emit_status_json(vendorStatus.constData());
}
