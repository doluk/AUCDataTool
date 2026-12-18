// SPDX-FileCopyrightText: 2026 Lukas Dobler
// SPDX-License-Identifier: LGPL-3.0-or-later
#pragma once

#include "Colormap.h"
#include "PlotSeries.h"
#include "ScanPlot.h"
#include "SurfaceGrid.h"

#include "auc/Channel.h"
#include "auc/Dataset.h"
#include "auc/FolderWatcher.h"
#include "auc/Noise.h"
#include "auc/Processing.h"

#include <QFutureWatcher>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <optional>

/// What is shown for intensity data.
enum class DisplayMode { Intensity = 0, Absorbance = 1 };

/// How the reference intensity I0 is formed from the reference channel.
enum class ReferenceMode {
    ScanByScan = 0,  ///< sample scan i against reference scan i (LabVIEW: reference channel)
    MeanOfScans = 1, ///< against the mean of reference scans [first, last] (LabVIEW: reference scans)
    RadialArea = 2,  ///< scan i against the mean of scan i over r ∈ [refR1, refR2] of the reference
                     ///< channel, or of the channel itself if none is chosen (not in LabVIEW)
};

/// Per-channel view settings, remembered when switching channels.
struct ChannelSettings {
    std::size_t wavelengthIndex = 0;
    bool mwa = false;           ///< average over a wavelength range
    double mwaFrom = 0, mwaTo = 0;
    DisplayMode display = DisplayMode::Intensity;
    int reference = -1;         ///< channel index, -1 = none
    ReferenceMode refMode = ReferenceMode::ScanByScan;
    int refFirst = 0, refLast = -1;
    double refR1 = 0.0, refR2 = 0.0;  ///< cm, region for ReferenceMode::RadialArea
    bool darkSubtracted = false;
    QHash<int, QVariantMap> curveStyles;  ///< individual scan style changes, by scan index
    bool initialised = false;
};

/// Processing options shared by all channels. Order of application: wavelength slice →
/// dark current → absorbance vs. reference → noise → scan selection → reverse → spike
/// filter → offset (air–air jitter correction for interference) → fringe jumps
/// (interference only) → mean removal → integration.
struct ProcessingOptions {
    bool reverse = false;
    bool removeSpikes = false;
    enum OffsetMode { OffsetNone, OffsetPoint, OffsetRegion } offsetMode = OffsetNone;
    double offsetR1 = 0.0, offsetR2 = 0.0;
    bool fringeJumps = false;
    double fringeAlign = 0.0;       ///< cm; ≤ 0 = the suggestion of analyzeFringeAlignment()
    double fringeThreshold = 0.5;   ///< fringes
    /// cm, meniscus and cell bottom; r2 ≤ r1 = from the end of the air–air baseline region
    /// (offset mode "region") to the last point, else the whole scan.
    double fringeR1 = 0.0, fringeR2 = 0.0;
    int firstScan = 0, lastScan = -1, everyNth = 1;
    bool integrate = false;
    double intR1 = 0.0, intR2 = 0.0;
    bool radialWeight = false;
    bool removeRiMean = false;      ///< subtract the mean of each scan
    bool removeTiMean = false;      ///< subtract the mean of each radius point over all scans
    bool showRiMean = false;
    bool showTiMean = false;
    double meanR1 = 0.0, meanR2 = 0.0;  ///< radius window of the means, either order; equal = whole scan
    Colormap::Kind colormap = Colormap::Viridis;
    bool applyTi = true, applyRi = true;
    bool spectrum = false;          ///< also compute spectra at a radius
    double specR = 0.0;             ///< cm
    double specWidth = 0.0;         ///< half-width of the averaged radius window, cm
};

/// What the 3D surface shows.
enum class SurfaceMode {
    RadiusTime = 0,        ///< current wavelength: radius × time, one row per selected scan
    RadiusWavelength = 1,  ///< one scan: radius × wavelength (multi-wavelength data)
};

/// Formats of exportData().
enum class ExportFormat { Csv = 0, Origin = 1, Beckman = 2, UltraScan = 3 };

/// Owns the opened channels, runs processing off the GUI thread and feeds the plots.
class AppController : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QVariantList channels READ channels NOTIFY channelsChanged)
    Q_PROPERTY(int currentIndex READ currentIndex WRITE setCurrentIndex NOTIFY currentIndexChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool live READ live NOTIFY liveChanged)
    Q_PROPERTY(QString liveFolder READ liveFolder NOTIFY liveChanged)

    Q_PROPERTY(ScanPlot* scanPlot READ scanPlot WRITE setScanPlot NOTIFY scanPlotChanged)
    Q_PROPERTY(ScanPlot* integralPlot READ integralPlot WRITE setIntegralPlot NOTIFY integralPlotChanged)
    Q_PROPERTY(ScanPlot* riMeanPlot READ riMeanPlot WRITE setRiMeanPlot NOTIFY riMeanPlotChanged)
    Q_PROPERTY(ScanPlot* tiMeanPlot READ tiMeanPlot WRITE setTiMeanPlot NOTIFY tiMeanPlotChanged)
    Q_PROPERTY(ScanPlot* spectrumPlot READ spectrumPlot WRITE setSpectrumPlot NOTIFY spectrumPlotChanged)
    // Run conditions of the current channel against time (one point per scan)
    Q_PROPERTY(ScanPlot* speedPlot READ speedPlot WRITE setSpeedPlot NOTIFY runPlotsChanged)
    Q_PROPERTY(ScanPlot* temperaturePlot READ temperaturePlot WRITE setTemperaturePlot NOTIFY runPlotsChanged)
    Q_PROPERTY(ScanPlot* omega2tPlot READ omega2tPlot WRITE setOmega2tPlot NOTIFY runPlotsChanged)
    /// Ranges of speed and temperature and the ω²t fit, as text.
    Q_PROPERTY(QString runConditions READ runConditions NOTIFY runConditionsChanged)
    /// The ω²t plot also shows ω²t logged per radius point (sweep logs, .tr).
    Q_PROPERTY(bool runSweepLog READ runSweepLog NOTIFY runConditionsChanged)

    // Scan timing of the current channel's run (absorbance, pseudo-absorbance or intensity, any file format): all
    // cells interleaved, the intervals per cell transition and per cell.
    Q_PROPERTY(bool hasScanTiming READ hasScanTiming NOTIFY datasetChanged)
    /// Interval to the next scan (any cell) against time, one curve per cell just scanned.
    Q_PROPERTY(ScanPlot* timingPlot READ timingPlot WRITE setTimingPlot NOTIFY timingPlotsChanged)
    /// Intervals per cell transition (x, log scale) in rows (y = −row).
    Q_PROPERTY(ScanPlot* transitionPlot READ transitionPlot WRITE setTransitionPlot NOTIFY timingPlotsChanged)
    Q_PROPERTY(QString timingSummary READ timingSummary NOTIFY scanTimingChanged)
    Q_PROPERTY(QString timingTimeLabel READ timingTimeLabel NOTIFY scanTimingChanged)
    /// [{ label, color }] per cell in acquisition order.
    Q_PROPERTY(QVariantList timingLegend READ timingLegend NOTIFY scanTimingChanged)
    /// Rows of the transition plot: [{ value, label }] (y ticks) and [{ x, y, text, right }].
    Q_PROPERTY(QVariantList timingTransitionTicks READ timingTransitionTicks NOTIFY scanTimingChanged)
    Q_PROPERTY(QVariantList timingTransitionNotes READ timingTransitionNotes NOTIFY scanTimingChanged)
    /// Times (in the time unit) at which a cell was skipped, as fixed markers [{ value, color, label, key, fixed }].
    Q_PROPERTY(QVariantList timingSkipMarkers READ timingSkipMarkers NOTIFY scanTimingChanged)
    /// Per cell: [{ title, info, color, notes: [{ x, y, text }] }]; plots via setTimingCellPlot().
    Q_PROPERTY(QVariantList timingCells READ timingCells NOTIFY scanTimingChanged)
    /// Sweep logs of the multi-wavelength detector (.tr): time since the sweep start against
    /// radius (one curve per scan) and the rotor speed during the sweeps against time.
    Q_PROPERTY(bool timingHasSweeps READ timingHasSweeps NOTIFY scanTimingChanged)
    Q_PROPERTY(QString timingSweepInfo READ timingSweepInfo NOTIFY scanTimingChanged)
    Q_PROPERTY(ScanPlot* sweepPlot READ sweepPlot WRITE setSweepPlot NOTIFY timingPlotsChanged)
    Q_PROPERTY(ScanPlot* sweepSpeedPlot READ sweepSpeedPlot WRITE setSweepSpeedPlot NOTIFY timingPlotsChanged)

    // Current channel
    Q_PROPERTY(int scanCount READ scanCount NOTIFY datasetChanged)
    Q_PROPERTY(double radiusMin READ radiusMin NOTIFY datasetChanged)
    Q_PROPERTY(double radiusMax READ radiusMax NOTIFY datasetChanged)
    Q_PROPERTY(QString runInfo READ runInfo NOTIFY viewChanged)
    Q_PROPERTY(QString yLabel READ yLabel NOTIFY viewChanged)
    Q_PROPERTY(QString xLabel READ xLabel NOTIFY datasetChanged)
    /// The channel has several wavelengths, so spectra and the radius × λ surface exist.
    Q_PROPERTY(bool hasSpectra READ hasSpectra NOTIFY datasetChanged)
    Q_PROPERTY(bool dataIsAbsorbance READ dataIsAbsorbance NOTIFY datasetChanged)
    Q_PROPERTY(bool hasDarkCurrent READ hasDarkCurrent NOTIFY datasetChanged)
    /// Rayleigh interference data (fringe-jump correction applies).
    Q_PROPERTY(bool isInterference READ isInterference NOTIFY datasetChanged)

    // Wavelength (per channel)
    Q_PROPERTY(int wavelengthCount READ wavelengthCount NOTIFY datasetChanged)
    Q_PROPERTY(double wavelengthMin READ wavelengthMin NOTIFY datasetChanged)
    Q_PROPERTY(double wavelengthMax READ wavelengthMax NOTIFY datasetChanged)
    Q_PROPERTY(int wavelengthIndex READ wavelengthIndex WRITE setWavelengthIndex NOTIFY viewChanged)
    Q_PROPERTY(double wavelength READ wavelength NOTIFY viewChanged)
    Q_PROPERTY(bool mwa READ mwa WRITE setMwa NOTIFY viewChanged)
    Q_PROPERTY(double mwaFrom READ mwaFrom WRITE setMwaFrom NOTIFY viewChanged)
    Q_PROPERTY(double mwaTo READ mwaTo WRITE setMwaTo NOTIFY viewChanged)

    // Reference / display (per channel)
    Q_PROPERTY(int displayMode READ displayMode WRITE setDisplayMode NOTIFY viewChanged)
    Q_PROPERTY(QVariantList referenceChoices READ referenceChoices NOTIFY channelsChanged)
    Q_PROPERTY(int referenceChoice READ referenceChoice WRITE setReferenceChoice NOTIFY viewChanged)
    Q_PROPERTY(int referenceMode READ referenceMode WRITE setReferenceMode NOTIFY viewChanged)
    Q_PROPERTY(int refFirst READ refFirst WRITE setRefFirst NOTIFY viewChanged)
    Q_PROPERTY(int refLast READ refLast WRITE setRefLast NOTIFY viewChanged)
    Q_PROPERTY(int referenceScanCount READ referenceScanCount NOTIFY viewChanged)
    Q_PROPERTY(double refR1 READ refR1 WRITE setRefR1 NOTIFY viewChanged)
    Q_PROPERTY(double refR2 READ refR2 WRITE setRefR2 NOTIFY viewChanged)
    Q_PROPERTY(bool darkSubtracted READ darkSubtracted WRITE setDarkSubtracted NOTIFY viewChanged)
    Q_PROPERTY(QString processingError READ processingError NOTIFY processingErrorChanged)

    // Processing options (all channels)
    Q_PROPERTY(bool reverse MEMBER m_optReverse NOTIFY optionsChanged)
    Q_PROPERTY(bool removeSpikes MEMBER m_optSpikes NOTIFY optionsChanged)
    Q_PROPERTY(int offsetMode MEMBER m_optOffsetMode NOTIFY optionsChanged)
    Q_PROPERTY(double offsetR1 MEMBER m_optOffsetR1 NOTIFY optionsChanged)
    Q_PROPERTY(double offsetR2 MEMBER m_optOffsetR2 NOTIFY optionsChanged)
    Q_PROPERTY(bool fringeJumps MEMBER m_optFringe NOTIFY optionsChanged)
    Q_PROPERTY(double fringeAlign MEMBER m_optFringeAlign NOTIFY optionsChanged)
    Q_PROPERTY(double fringeThreshold MEMBER m_optFringeThreshold NOTIFY optionsChanged)
    Q_PROPERTY(double fringeR1 MEMBER m_optFringeR1 NOTIFY optionsChanged)
    Q_PROPERTY(double fringeR2 MEMBER m_optFringeR2 NOTIFY optionsChanged)
    /// Result of the fringe-jump correction of the current channel: r1, r2 (solution column
    /// used), limitsAuto (estimated, not set), valid, alignment (used),
    /// iso and isoFringes (first/last-scan crossing and its value), jumps, centre, stableValid,
    /// stableLo, stableHi, stableAlign (route A), selfConsistentValid, selfConsistent (route B).
    Q_PROPERTY(QVariantMap fringeInfo READ fringeInfo NOTIFY fringeInfoChanged)
    Q_PROPERTY(int firstScan MEMBER m_optFirst NOTIFY optionsChanged)
    Q_PROPERTY(int lastScan MEMBER m_optLast NOTIFY optionsChanged)
    Q_PROPERTY(int everyNth MEMBER m_optNth NOTIFY optionsChanged)
    Q_PROPERTY(bool integrate MEMBER m_optIntegrate NOTIFY optionsChanged)
    Q_PROPERTY(double intR1 MEMBER m_optIntR1 NOTIFY optionsChanged)
    Q_PROPERTY(double intR2 MEMBER m_optIntR2 NOTIFY optionsChanged)
    Q_PROPERTY(bool radialWeight MEMBER m_optRadialWeight NOTIFY optionsChanged)
    Q_PROPERTY(bool removeRiMean MEMBER m_optRemoveRi NOTIFY optionsChanged)
    Q_PROPERTY(bool removeTiMean MEMBER m_optRemoveTi NOTIFY optionsChanged)
    Q_PROPERTY(bool showRiMean MEMBER m_optShowRi NOTIFY optionsChanged)
    Q_PROPERTY(bool showTiMean MEMBER m_optShowTi NOTIFY optionsChanged)
    Q_PROPERTY(double meanR1 MEMBER m_optMeanR1 NOTIFY optionsChanged)
    Q_PROPERTY(double meanR2 MEMBER m_optMeanR2 NOTIFY optionsChanged)
    Q_PROPERTY(int colormap MEMBER m_optColormap NOTIFY optionsChanged)
    Q_PROPERTY(bool applyTiNoise MEMBER m_optApplyTi NOTIFY optionsChanged)
    Q_PROPERTY(bool applyRiNoise MEMBER m_optApplyRi NOTIFY optionsChanged)
    Q_PROPERTY(bool showSpectrum MEMBER m_optSpectrum NOTIFY optionsChanged)
    Q_PROPERTY(double spectrumRadius MEMBER m_optSpecR NOTIFY optionsChanged)
    Q_PROPERTY(double spectrumWidth MEMBER m_optSpecWidth NOTIFY optionsChanged)

    // 3D surface (computed only while shown)
    Q_PROPERTY(bool surfaceSupported READ surfaceSupported CONSTANT)
    Q_PROPERTY(bool surfaceActive READ surfaceActive WRITE setSurfaceActive NOTIFY surfaceSettingsChanged)
    Q_PROPERTY(int surfaceMode READ surfaceMode WRITE setSurfaceMode NOTIFY surfaceSettingsChanged)
    /// Scan index for the radius × λ surface, −1 = last scan.
    Q_PROPERTY(int surfaceScan READ surfaceScan WRITE setSurfaceScan NOTIFY surfaceSettingsChanged)
    /// Radius × time surface: time axis as ω²t instead of minutes.
    Q_PROPERTY(bool surfaceOmega2t READ surfaceOmega2t WRITE setSurfaceOmega2t NOTIFY surfaceSettingsChanged)
    Q_PROPERTY(QString surfaceTitle READ surfaceTitle NOTIFY surfaceChanged)

    // Export / print
    Q_PROPERTY(bool exporting READ exporting NOTIFY exportingChanged)
    Q_PROPERTY(bool canPrint READ canPrint CONSTANT)

    // Noise files of the current channel
    Q_PROPERTY(QString tiNoiseName READ tiNoiseName NOTIFY noiseChanged)
    Q_PROPERTY(QString riNoiseName READ riNoiseName NOTIFY noiseChanged)

public:
    explicit AppController(QObject* parent = nullptr);
    ~AppController() override;

    QVariantList channels() const;
    int currentIndex() const { return m_current; }
    void setCurrentIndex(int i);
    QString status() const { return m_status; }
    bool busy() const { return m_busy; }
    bool live() const { return m_watcher.isActive(); }
    QString liveFolder() const { return m_watcher.folder(); }

    ScanPlot* scanPlot() const { return m_scanPlot; }
    void setScanPlot(ScanPlot* p);
    ScanPlot* integralPlot() const { return m_integralPlot; }
    ScanPlot* riMeanPlot() const { return m_riMeanPlot; }
    ScanPlot* tiMeanPlot() const { return m_tiMeanPlot; }
    void setIntegralPlot(ScanPlot* p);
    void setRiMeanPlot(ScanPlot* p);
    void setTiMeanPlot(ScanPlot* p);
    ScanPlot* spectrumPlot() const { return m_spectrumPlot; }
    void setSpectrumPlot(ScanPlot* p);
    ScanPlot* speedPlot() const { return m_speedPlot; }
    void setSpeedPlot(ScanPlot* p);
    ScanPlot* temperaturePlot() const { return m_temperaturePlot; }
    void setTemperaturePlot(ScanPlot* p);
    ScanPlot* omega2tPlot() const { return m_omega2tPlot; }
    void setOmega2tPlot(ScanPlot* p);
    QString runConditions() const { return m_runConditions; }
    bool runSweepLog() const { return m_runSweepLog; }

    bool hasScanTiming() const;
    ScanPlot* timingPlot() const { return m_timingPlot; }
    void setTimingPlot(ScanPlot* p);
    ScanPlot* transitionPlot() const { return m_transitionPlot; }
    void setTransitionPlot(ScanPlot* p);
    QString timingSummary() const { return m_timing.summary; }
    QString timingTimeLabel() const { return m_timing.timeLabel; }
    QVariantList timingLegend() const { return m_timing.legend; }
    QVariantList timingTransitionTicks() const { return m_timing.transitionTicks; }
    QVariantList timingTransitionNotes() const { return m_timing.transitionNotes; }
    QVariantList timingSkipMarkers() const { return m_timing.skipMarkers; }
    QVariantList timingCells() const { return m_timing.cells; }
    bool timingHasSweeps() const { return m_timing.sweeps != nullptr; }
    QString timingSweepInfo() const { return m_timing.sweepInfo; }
    ScanPlot* sweepPlot() const { return m_sweepPlot; }
    void setSweepPlot(ScanPlot* p);
    ScanPlot* sweepSpeedPlot() const { return m_sweepSpeedPlot; }
    void setSweepSpeedPlot(ScanPlot* p);
    /// Registers the plot of cell `index` of timingCells (called by its delegate).
    Q_INVOKABLE void setTimingCellPlot(int index, ScanPlot* plot);
    Q_INVOKABLE ScanPlot* timingCellPlot(int index) const;

    int scanCount() const;
    double radiusMin() const;
    double radiusMax() const;
    QString runInfo() const;
    QString yLabel() const;
    QString xLabel() const;
    bool hasSpectra() const;
    bool dataIsAbsorbance() const;
    bool hasDarkCurrent() const;
    bool isInterference() const;
    QVariantMap fringeInfo() const { return m_fringeInfo; }

    int wavelengthCount() const;
    double wavelengthMin() const;
    double wavelengthMax() const;
    int wavelengthIndex() const;
    void setWavelengthIndex(int i);
    double wavelength() const;
    bool mwa() const;
    void setMwa(bool on);
    double mwaFrom() const;
    void setMwaFrom(double nm);
    double mwaTo() const;
    void setMwaTo(double nm);

    int displayMode() const;
    void setDisplayMode(int m);
    QVariantList referenceChoices() const;
    int referenceChoice() const;
    void setReferenceChoice(int c);
    int referenceMode() const;
    void setReferenceMode(int m);
    int refFirst() const;
    void setRefFirst(int s);
    int refLast() const;
    void setRefLast(int s);
    int referenceScanCount() const;
    double refR1() const;
    void setRefR1(double r);
    double refR2() const;
    void setRefR2(double r);
    bool darkSubtracted() const;
    void setDarkSubtracted(bool on);
    QString processingError() const { return m_processingError; }

    QString tiNoiseName() const;
    QString riNoiseName() const;

    static bool surfaceSupported();
    bool surfaceActive() const { return m_surfaceActive; }
    void setSurfaceActive(bool on);
    int surfaceMode() const { return int(m_surfaceMode); }
    void setSurfaceMode(int m);
    int surfaceScan() const { return m_surfaceScan; }
    void setSurfaceScan(int s);
    bool surfaceOmega2t() const { return m_surfaceOmega2t; }
    void setSurfaceOmega2t(bool on);
    QString surfaceTitle() const { return m_surface ? m_surface->title : QString(); }
    /// Latest surface data (null if the surface is not shown or not available).
    SurfaceGridPtr surfaceGrid() const { return m_surface; }

    bool exporting() const { return m_export.isRunning(); }
    static bool canPrint();

    Q_INVOKABLE void openFiles(const QList<QUrl>& urls);
    Q_INVOKABLE void openFolder(const QUrl& url, bool watchLive);
    Q_INVOKABLE void stopLive();
    Q_INVOKABLE void closeAll();
    Q_INVOKABLE bool exportCsv(const QUrl& url);
    /// Writes the RI mean (per scan) or the TI mean (per radius point) of the current view as CSV.
    Q_INVOKABLE bool exportMeans(bool ti, const QUrl& url);
    /// Exports the processed data (all current processing options) as `format`
    /// (ExportFormat) to a file (CSV, Origin) or folder (Beckman, UltraScan). With
    /// `allWavelengths`, every `step`-th wavelength in [fromNm, toNm] is processed and
    /// written; otherwise the current wavelength (or MWA range). Runs in the background.
    Q_INVOKABLE void exportData(int format, const QUrl& target, bool allWavelengths, double fromNm, double toNm, int step);
    /// Prints an image (a grabbed plot) with the run information as caption.
    Q_INVOKABLE void printImage(const QVariant& image, const QString& caption);
    /// Saves an image as PNG/JPEG, or PDF (vector page with caption) by the file suffix.
    Q_INVOKABLE bool saveImage(const QVariant& image, const QUrl& url, const QString& caption);
    Q_INVOKABLE bool loadNoise(const QUrl& url, bool ti);
    Q_INVOKABLE void clearNoise(bool ti);
    Q_INVOKABLE void stepWavelength(int delta);
    /// Index of the current channel's wavelength nearest to `nm`.
    Q_INVOKABLE int wavelengthIndexOf(double nm) const;
    /// Opens files/folders given as plain paths (command line).
    void openPaths(const QStringList& paths);

signals:
    void channelsChanged();
    void currentIndexChanged();
    void statusChanged();
    void busyChanged();
    void liveChanged();
    void scanPlotChanged();
    void integralPlotChanged();
    void riMeanPlotChanged();
    void tiMeanPlotChanged();
    void spectrumPlotChanged();
    void runPlotsChanged();
    void runConditionsChanged();
    void timingPlotsChanged();
    void scanTimingChanged();
    void surfaceSettingsChanged();
    void surfaceChanged();
    void exportingChanged();
    void exportFinished(bool ok, const QString& message);
    void datasetChanged();
    void viewChanged();
    void optionsChanged();
    void noiseChanged();
    void processingErrorChanged();
    void fringeInfoChanged();
    void processed(double milliseconds);

private:
    struct Entry {
        auc::ChannelPtr src;
        ChannelSettings view;
        std::optional<auc::noise::NoiseVector> ti, ri;
        QString tiPath, riPath;
    };

    /// Everything the worker needs – copied, so the GUI may change state meanwhile.
    struct Job {
        auc::ChannelPtr src, ref;
        ChannelSettings view;
        ProcessingOptions opt;
        std::optional<auc::noise::NoiseVector> ti, ri;
        quint64 generation = 0;
        bool keepView = false;
        bool surface = false;
        SurfaceMode surfaceMode = SurfaceMode::RadiusTime;
        bool surfaceOmega2t = false;
        int surfaceScan = -1;
        bool plots = true;  ///< false: only the processed dataset (export)
        bool spectrumDeferred = false;  ///< spectra skipped while hidden (3D tab); keep the plot
        QString yLabel;     ///< value axis title (surface)
    };
    /// RI and TI means of the data before their removal, with what the export needs.
    struct MeanData {
        std::vector<int> scanNumber;  ///< 1-based source scan number
        std::vector<double> seconds, omega2t, ri;
        std::vector<double> radius, ti;
        QString corrections;  ///< processing in effect, for the export header
        bool valid = false;
    };
    struct Result {
        quint64 generation = 0;
        PlotSeriesPtr scans, integral, spectrum, riMean, tiMean;
        std::shared_ptr<const MeanData> means;
        SurfaceGridPtr surface;
        QString surfaceError;
        std::shared_ptr<const auc::Dataset> processed;
        std::vector<int> scanIds;  ///< source scan index of each processed scan
        double ms = 0.0;
        bool keepView = false;
        bool spectrumDeferred = false;
        QVariantMap fringe;  ///< see fringeInfo; empty if the correction did not run
        QString error;      ///< processing could not run (nothing shown)
        QString warning;    ///< ran, but something was skipped (noise, scans)
    };

    void addChannels(const auc::OpenResult& res, bool selectFirstNew);
    void initSettings(int index);
    void reprocess(bool keepView);
    void updateRunPlots();
    /// Recomputes the scan timing if the current run or its files changed.
    void updateScanTiming(bool force = false);
    Job makeJob(const Entry& e) const;
    static void computeSpectrum(const Job& job, const std::vector<std::size_t>& selected, Result& res, QStringList& warnings);
    static SurfaceGridPtr computeSurface(const Job& job, const auc::Dataset& processed, QString& error);
    QString spectrumKey() const;
    void onProcessed();
    void liveUpdate();
    void setStatus(const QString& s);
    void setBusy(bool b);
    ProcessingOptions currentOptions() const;
    static Result runProcessing(Job job);
    Entry* current();
    const Entry* current() const;
    const auc::ChannelSource* currentSrc() const;
    static QString channelTitle(const auc::ChannelSource& c);

    QList<Entry> m_entries;
    int m_current = -1;
    QString m_status;
    QString m_processingError;
    QVariantMap m_fringeInfo;
    bool m_busy = false;
    quint64 m_generation = 0;
    bool m_pending = false;
    bool m_pendingKeepView = true;
    QFutureWatcher<Result> m_future;
    QFutureWatcher<QString> m_export;
    std::shared_ptr<const auc::Dataset> m_processed;
    auc::FolderWatcher m_watcher;
    QTimer m_liveTimer;
    QPointer<ScanPlot> m_scanPlot;
    QPointer<ScanPlot> m_integralPlot;
    QPointer<ScanPlot> m_riMeanPlot, m_tiMeanPlot;
    std::shared_ptr<const MeanData> m_means;
    QString m_meansInfo;  ///< runInfo() of the channel the means belong to
    QPointer<ScanPlot> m_spectrumPlot;
    QPointer<ScanPlot> m_speedPlot, m_temperaturePlot, m_omega2tPlot;
    QString m_runConditions;
    bool m_runSweepLog = false;

    struct Timing {
        QString key;  ///< run folder and file count the data was computed for
        QString summary, timeLabel;
        QVariantList legend, transitionTicks, transitionNotes, skipMarkers, cells;
        PlotSeriesPtr interleaved, transitions;
        std::vector<PlotSeriesPtr> cellSeries;
        PlotSeriesPtr sweeps, sweepSpeed;  ///< null without sweep logs
        QString sweepInfo;
    } m_timing;
    QPointer<ScanPlot> m_timingPlot, m_transitionPlot, m_sweepPlot, m_sweepSpeedPlot;
    QHash<int, QPointer<ScanPlot>> m_timingCellPlots;
    QString m_lastSpectrumKey;
    SurfaceGridPtr m_surface;
    bool m_surfaceActive = false;
    SurfaceMode m_surfaceMode = SurfaceMode::RadiusTime;
    bool m_surfaceOmega2t = false;
    int m_surfaceScan = -1;

    bool m_optReverse = false;
    bool m_optSpikes = false;
    int m_optOffsetMode = 0;
    double m_optOffsetR1 = 0.0, m_optOffsetR2 = 0.0;
    bool m_optFringe = false;
    double m_optFringeAlign = 0.0;
    double m_optFringeThreshold = 0.5;
    double m_optFringeR1 = 0.0, m_optFringeR2 = 0.0;
    int m_optFirst = 0, m_optLast = -1, m_optNth = 1;
    bool m_optIntegrate = false;
    double m_optIntR1 = 0.0, m_optIntR2 = 0.0;
    bool m_optRadialWeight = false;
    bool m_optRemoveRi = false, m_optRemoveTi = false;
    bool m_optShowRi = false, m_optShowTi = false;
    double m_optMeanR1 = 0.0, m_optMeanR2 = 0.0;
    int m_optColormap = Colormap::Viridis;
    bool m_optApplyTi = true;
    bool m_optApplyRi = true;
    bool m_optSpectrum = false;
    double m_optSpecR = 0.0;
    double m_optSpecWidth = 0.005;
};
