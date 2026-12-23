#pragma once

#include <QWidget>
#include <QByteArray>
#include <QString>

#include <array>
#include <thread>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>

class QCheckBox;
class QComboBox;
class QEvent;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTimer;
class QResizeEvent;
class QToolButton;
class HistoryChartWidget;
class SparklineWidget;

class SrtlaDock final : public QWidget {
public:
	explicit SrtlaDock(QWidget *parent = nullptr);
	~SrtlaDock() override;

	void refreshAdapters();
	void stopOutput();
	void onOutputStopped(struct obs_output *output, int code, const QString &error);
	void reloadProfile();
	bool sharesEncoderWith(struct obs_output *other) const;
	QByteArray websocketStatusJson();
	bool websocketSetOutputActive(bool active, QString &error);
	bool websocketSetLinkEnabled(std::uint64_t linkId, bool enabled, QString &error);
	bool websocketSetBitrateControl(bool automatic, int manualBitrateKbps, QString &error);
	bool websocketSetMaxBitrate(int maxBitrateKbps, QString &error);

protected:
	void resizeEvent(QResizeEvent *event) override;
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	void toggleOutput();
	void refreshStatus();
	void arrangeOverview();
	void applyAdapterVisibility();
	void updateOverviewSparklines();
	void updateHistoryPanel();
	void saveSelectedLinks();
	void showSimplePage();
	void showAdvancedPage();
	void syncSimpleView();
	bool scheduleAutoRetry(const QString &detail);
	void onStartFinished(bool started);
	void updateSimpleChart();
	void loadProfile();
	bool saveProfile();

	QPushButton *startStop_ = nullptr;
	QStackedWidget *stack_ = nullptr;
	QLabel *simpleStatus_ = nullptr;
	QLabel *simpleDetail_ = nullptr;
	QPushButton *simpleStart_ = nullptr;
	QPushButton *advancedButton_ = nullptr;
	QPushButton *backButton_ = nullptr;
	QComboBox *encoderSource_ = nullptr;
	QCheckBox *autoBitrate_ = nullptr;
	QSpinBox *manualBitrate_ = nullptr;
	QSpinBox *maxBitrate_ = nullptr;
	QLabel *state_ = nullptr;
	QLabel *overviewTitle_ = nullptr;
	QLabel *trendHint_ = nullptr;
	QGridLayout *overviewLayout_ = nullptr;
	std::array<QWidget *, 6> metricTiles_{};
	std::array<QLabel *, 6> metricValues_{};
	std::array<SparklineWidget *, 6> metricSparklines_{};
	std::array<std::deque<double>, 6> metricHistory_{};
	QTableWidget *links_ = nullptr;
	QCheckBox *showAllAdapters_ = nullptr;
	QLabel *adapterCount_ = nullptr;
	QLabel *historyTitle_ = nullptr;
	QLabel *historyNow_ = nullptr;
	QComboBox *historyRange_ = nullptr;
	QToolButton *historyCollapse_ = nullptr;
	std::array<HistoryChartWidget *, 3> historyCharts_{};
	QWidget *historyPanel_ = nullptr;
	HistoryChartWidget *simpleChart_ = nullptr;
	QLabel *simpleNow_ = nullptr;
	// Totals across all adapters (Mb/s): offered, delivered, CC target.
	std::array<std::deque<double>, 3> totalHistory_{};
	std::unordered_map<std::string, std::array<std::deque<double>, 6>> linkHistory_;
	std::string selectedLinkKey_;
	int historyWindowSeconds_ = 60;
	QTimer *timer_ = nullptr;
	bool running_ = false;
	int latency_ms_ = 2000;
	int pbkeylen_ = 16;
	bool advancedUnlocked_ = false;
	// Silent automatic retries when the very first connection attempt times out.
	int autoRetriesLeft_ = 0;
	bool retryPending_ = false;
	bool retrying_ = false;
	bool wentLive_ = false;
	// obs_output_start() waits for the server, so it runs on a worker thread.
	std::thread startThread_;
	bool startInFlight_ = false;
	bool cancelStart_ = false;
	// Exit confirmation while streaming (see eventFilter).
	bool exitDialogOpen_ = false;
	bool exitConfirmed_ = false;
	std::unordered_map<std::string, bool> selected_;
	struct obs_output *output_ = nullptr;
	struct obs_data *settings_ = nullptr;
};
