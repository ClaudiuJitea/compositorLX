// Export As › MOV and movie layers through canvas changes (macOS 2.2 MovieExportTests, MoviePlaybackTests).

#include "core/EditorSession.h"
#include "io/MovieDecoder.h"
#include "io/MovieExporter.h"
#include "rendering/DeepImage.h"
#include "rendering/LayerRenderer.h"
#include "ui/MainWindow.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <memory>

using namespace compositor;

class TestMovieExport : public QObject {
    Q_OBJECT

    static QString movie(const char *name) { return QStringLiteral(FIXTURES_DIR) + QStringLiteral("/movies/") + QLatin1String(name); }
    static bool fileOf(const QString &path, const QByteArray &data) { QFile f(path); return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size(); }
    static QByteArray bytesOf(const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }

    static std::unique_ptr<EditorSession> session(const QStringList &clips, const QSize &size)
    {
        auto made = std::make_unique<EditorSession>();
        made->createDocument(size.width(), size.height());
        for (const QString &clip : clips) {
            QString error;
            if (!made->insertMovie(clip, std::nullopt, &error)) qFatal("%s", qPrintable(error));
        }
        return made;
    }
    static Layer &layer(EditorSession &session, int movie = 0)
    {
        for (Layer &l : session.document()->layers) if (l.movie && !movie--) return l;
        qFatal("no movie layer");
    }
    // The document as a still export of it gives it, with each movie at `seconds`, held on its last frame after its end.
    static QImage still(const Document &document, double seconds, const QSize &size)
    {
        Document shown = document;
        for (Layer &l : shown.layers) if (l.movie) l.image = MovieDecoder::open(EditorSession::moviePath(*l.movie))->frame(seconds);
        const QImage flat = DeepImage::dithered(LayerRenderer::flattened(shown)).scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QImage result(size, QImage::Format_RGB888);
        result.fill(Qt::black);
        QPainter(&result).drawImage(0, 0, flat);
        return result;
    }
    static double difference(const QImage &a, const QImage &b)
    {
        if (a.size() != b.size()) return 999;
        const QImage x = a.convertToFormat(QImage::Format_RGB888), y = b.convertToFormat(QImage::Format_RGB888);
        double sum = 0;
        for (int row = 0; row < x.height(); ++row) for (int i = 0; i < x.width() * 3; ++i) sum += std::abs(int(x.constScanLine(row)[i]) - int(y.constScanLine(row)[i]));
        return sum / (double(x.width()) * x.height() * 3);
    }

    QTemporaryDir dir_;
    QString output(const char *name = "out.mov") const { return dir_.filePath(QLatin1String(name)); }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("compositor-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("movie-export"));
        QSettings().clear();
        QSettings().setValue(QStringLiteral("moviePlaybackMuted"), true);
        if (!MovieExporter::isAvailable()) QSKIP("this FFmpeg has no movie encoder");
    }

    // Every frame is what a still export of the document on that frame gives, adjusted, at the export's size, with the
    // movie's length, frames and sound.
    void playsThroughAdjustments_data()
    {
        QTest::addColumn<QString>("clip");
        QTest::addColumn<bool>("sound");
        QTest::newRow("sound") << movie("sound.mp4") << true;
        QTest::newRow("hdr") << movie("pq.mp4") << false;
    }
    void playsThroughAdjustments()
    {
        QFETCH(QString, clip);
        QFETCH(bool, sound);
        const auto made = session({clip}, QSize(70, 60));
        QVERIFY(made->addAdjustment(QStringLiteral("Invert")));
        const Document snapshot = *made->document();
        // Something is already there: it's replaced, as the save panel asked.
        QVERIFY(fileOf(output(), "x"));
        QString error;
        QVector<double> told;
        QVERIFY2(MovieExporter::write(snapshot, QSize(351, 301), MovieQuality::High, Qt::black, output(), &error, [&](double done) { told << done; return true; }), qPrintable(error));
        QVERIFY(!told.isEmpty() && std::is_sorted(told.cbegin(), told.cend()) && told.last() <= 1);
        QCOMPARE(QDir(dir_.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{QStringLiteral("out.mov")});
        const auto result = MovieDecoder::open(output(), &error), source = MovieDecoder::open(clip);
        QVERIFY2(result, qPrintable(error));
        QCOMPARE(result->info().size, QSize(350, 300));
        QVERIFY(std::abs(result->info().duration - source->info().duration) < .05);
        QVERIFY(std::abs(result->info().frameRate - source->info().frameRate) < .5);
        QCOMPARE(result->info().hasAudio, sound);
        QVERIFY(!result->info().hdr);
        const double frame = 1 / source->info().frameRate;
        const int count = qRound(source->info().duration / frame);
        for (int i : {0, count / 2, count - 1}) {
            const double at = (i + .5) * frame, off = difference(result->frame(at), still(snapshot, at, QSize(350, 300)));
            QVERIFY2(off < 5, qPrintable(QStringLiteral("frame %1: %2 levels off").arg(i).arg(off)));
        }
    }

    // A phone's movie recorded upright comes out upright.
    void turnsAsTheLayerDoes()
    {
        const auto made = session({movie("frame-picker-portrait.mov")}, QSize(48, 80));
        QCOMPARE(layer(*made).image.size(), QSize(48, 80));
        QString error;
        QVERIFY2(MovieExporter::write(*made->document(), QSize(48, 80), MovieQuality::High, Qt::black, output(), &error), qPrintable(error));
        const auto result = MovieDecoder::open(output());
        QVERIFY(result);
        for (double at : {0., 1.75}) {
            const double off = difference(result->frame(at), still(*made->document(), at, QSize(48, 80)));
            QVERIFY2(off < 6, qPrintable(QStringLiteral("%1 levels off at %2").arg(off).arg(at)));
        }
    }

    // The longest movie sets the length, and a shorter one over it holds its last frame.
    void playsSeveral()
    {
        const auto made = session({movie("sound.mp4"), movie("rot90.mov")}, QSize(128, 96));
        layer(*made, 0).transform = {QPointF(), QSizeF(128, 96)};
        QVERIFY(layer(*made, 1).movie->duration < 1.1);
        QString error;
        QVERIFY2(MovieExporter::write(*made->document(), QSize(128, 96), MovieQuality::High, Qt::black, output(), &error), qPrintable(error));
        const auto result = MovieDecoder::open(output());
        QVERIFY(std::abs(result->info().duration - 2) < .05);
        QVERIFY(result->info().hasAudio);
        for (double at : {.05, .55, 1.75}) {
            const double off = difference(result->frame(at), still(*made->document(), at, QSize(128, 96)));
            QVERIFY2(off < 6, qPrintable(QStringLiteral("%1 levels off at %2").arg(off).arg(at)));
        }
        // Hidden, it neither plays nor counts.
        layer(*made, 0).visible = false;
        QCOMPARE(MovieExporter::movieLayers(*made->document()).size(), 1);
        QVERIFY(MovieExporter::write(*made->document(), QSize(128, 96), MovieQuality::Low, Qt::black, output(), &error));
        QVERIFY(std::abs(MovieDecoder::open(output())->info().duration - 1) < .3);
    }

    // Canceled, it leaves the file that was there; a movie that has gone says so.
    void stopsCleanly()
    {
        const QString clip = dir_.filePath(QStringLiteral("clip.mp4"));
        QVERIFY(QFile::copy(movie("sound.mp4"), clip));
        const auto made = session({clip}, QSize(64, 48));
        QVERIFY(fileOf(output(), "123"));
        QString error = QStringLiteral("before");
        QVERIFY(!MovieExporter::write(*made->document(), QSize(64, 48), MovieQuality::High, Qt::black, output(), &error, [](double done) { return done < .3; }));
        QVERIFY(error.isEmpty());
        QCOMPARE(bytesOf(output()), QByteArray("123"));
        QVERIFY(QFile::remove(clip));
        QVERIFY(!MovieExporter::write(*made->document(), QSize(64, 48), MovieQuality::High, Qt::black, output(), &error));
        QVERIFY2(error.contains(QStringLiteral("clip")), qPrintable(error));
        QCOMPARE(bytesOf(output()), QByteArray("123"));
        QCOMPARE(QDir(dir_.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{QStringLiteral("out.mov")});
    }

    // Medium and Low take less room, near what the dialog says, at the same size and length.
    void qualities()
    {
        // Busy footage, as a camera's is: the pattern moving under fine detail.
        QVERIFY(MovieExporter::share(MovieQuality::High) == 1 && MovieExporter::share(MovieQuality::Medium) < 1 && MovieExporter::share(MovieQuality::Low) < MovieExporter::share(MovieQuality::Medium));
        const auto made = session({movie("sound.mp4")}, QSize(640, 480));
        layer(*made).transform = {QPointF(-80, -60), QSizeF(800, 600), 12};
        const qint64 estimate = MovieExporter::estimatedSize(*made->document(), QSize(640, 480));
        QVERIFY(estimate > 0);
        qint64 last = std::numeric_limits<qint64>::max();
        for (MovieQuality quality : {MovieQuality::High, MovieQuality::Medium, MovieQuality::Low}) {
            QString error;
            QVERIFY2(MovieExporter::write(*made->document(), QSize(640, 480), quality, Qt::black, output(), &error), qPrintable(error));
            const qint64 size = QFileInfo(output()).size();
            qInfo("quality %d: %lld bytes, %.2f of the estimate", int(quality), size, double(size) / (double(estimate) * MovieExporter::share(quality)));
            QVERIFY(size < last);
            // The encoder works to a quality and stops at the rate the estimate names, so plain footage takes less of it.
            QVERIFY(double(size) / (double(estimate) * MovieExporter::share(quality)) < 1.6);
            last = size;
            QCOMPARE(MovieDecoder::open(output())->info().size, QSize(640, 480));
        }
    }

    // The size asked for, around where H.264 gives way to HEVC.
    void largeSizes_data()
    {
        QTest::addColumn<QSize>("size");
        for (const QSize &size : {QSize(3840, 2160), QSize(4096, 2160), QSize(3200, 3200), QSize(8192, 4096)})
            QTest::addRow("%dx%d", size.width(), size.height()) << size;
    }
    void largeSizes()
    {
        QFETCH(QSize, size);
        const auto made = session({movie("frame-picker-portrait.mov")}, QSize(60, 30));   // four frames
        QString error;
        QVERIFY2(MovieExporter::write(*made->document(), size, MovieQuality::Low, Qt::black, output(), &error), qPrintable(error));
        QCOMPARE(MovieDecoder::open(output())->info().size, size);
        QVERIFY(!MovieExporter::write(*made->document(), QSize(8194, 4096), MovieQuality::Low, Qt::black, output(), &error));
        QVERIFY(error.contains(QStringLiteral("8,192")));
    }

    // Export As's own button writes the movie, then closes the dialog.
    void exportsFromTheDialog()
    {
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        MainWindow window;
        window.resize(1000, 700);
        window.show();
        QVERIFY(window.openProject(movie("sound.mp4")));
        const QString path = output("dialog.mov");
        bool offered = false, barBefore = true, barDuring = false, closed = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto *format = dialog->findChild<QComboBox *>(QStringLiteral("exportFormat"));
            QVERIFY(format->findText(QStringLiteral("MOV")) >= 0);
            format->setCurrentIndex(format->findText(QStringLiteral("MOV")));
            auto *quality = dialog->findChild<QComboBox *>(QStringLiteral("exportMovieQuality"));
            offered = QTest::qWaitFor([&] { return quality->isVisibleTo(dialog); }, 5000);   // the options follow the format a moment later
            auto *bar = dialog->findChild<QProgressBar *>(QStringLiteral("exportMovieProgress"));
            barBefore = bar->isVisibleTo(dialog);
            auto *watch = new QTimer(dialog);
            connect(watch, &QTimer::timeout, dialog, [&, bar, dialog] { barDuring = barDuring || bar->isVisibleTo(dialog); });
            watch->start(1);
            connect(dialog, &QDialog::finished, &window, [&] { closed = true; });
            QTimer::singleShot(0, dialog, [&] {
                auto *files = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                QVERIFY(files);
                files->selectFile(path);
                static_cast<QDialog *>(files)->accept();
            });
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        window.findChild<QAction *>(QStringLiteral("commandExportAs"))->trigger();
        QVERIFY(closed);
        QVERIFY(offered);
        QVERIFY(!barBefore);
        QVERIFY(barDuring);
        const auto result = MovieDecoder::open(path);
        QVERIFY(result);
        QVERIFY(std::abs(result->info().duration - 2) < .05);
        // The next export starts from MOV again.
        QCOMPARE(window.session().exportedFormat, QStringLiteral("mov"));
        window.session().markSaved();
    }

    // Cropping, trimming and resizing the canvas move a movie layer; they don't touch its frames, so it's still a movie.
    void aMovieLayerStaysAMovieWhenTheCanvasChanges()
    {
        const auto made = session({movie("sound.mp4")}, QSize(1000, 800));
        layer(*made).transform = {QPointF(340, 310), QSizeF(320, 180)};
        const MovieLink link = *layer(*made).movie;
        const qint64 frame = layer(*made).image.cacheKey();
        QVERIFY(made->crop(QRect(400, 350, 200, 100)));
        QCOMPARE(made->document()->canvasSize, QSize(200, 100));
        QCOMPARE(*layer(*made).movie, link);
        QCOMPARE(layer(*made).image.cacheKey(), frame);
        QCOMPARE(layer(*made).transform.origin, QPointF(-60, -40));
        QCOMPARE(layer(*made).transform.size, QSizeF(320, 180));
        made->undo();
        QCOMPARE(made->document()->canvasSize, QSize(1000, 800));
        QVERIFY(made->resizeCanvas(QSize(1200, 900)));
        QCOMPARE(*layer(*made).movie, link);
        QVERIFY(made->trim());
        QCOMPARE(made->document()->canvasSize, QSize(320, 180));
        QCOMPARE(*layer(*made).movie, link);
    }

    void imageSizeScalesAMovieLayersBoxAndNotItsFrames()
    {
        const auto resized = [&](const QSize &size, double rotation) {
            const auto made = session({movie("sound.mp4")}, QSize(1000, 800));
            layer(*made).transform = {QPointF(340, 310), QSizeF(320, 180), rotation};
            if (!made->resizeImage(size, 72)) qFatal("not resized");
            return made->document()->layers.last();
        };
        const Layer half = resized(QSize(500, 400), 0);
        QVERIFY(half.movie && half.image.size() == QSize(64, 48));
        QCOMPARE(half.transform.origin, QPointF(170, 155));
        QCOMPARE(half.transform.size, QSizeF(160, 90));
        const Layer wide = resized(QSize(2000, 800), 0);
        QVERIFY(wide.movie);
        QCOMPARE(wide.transform.size, QSizeF(640, 180));
        const Layer turned = resized(QSize(500, 400), 30);
        QVERIFY(turned.movie);
        QCOMPARE(turned.transform.rotation, 30.0);
        // Turned and stretched it shears, so it's drawn as it looks: a still.
        QVERIFY(!resized(QSize(2000, 800), 30).movie);
    }

    // Copied to another project or duplicated, a movie is still a movie, at the frame it was on.
    void aMovieLayerStaysAMovieWhenItIsCopied()
    {
        const auto made = session({movie("sound.mp4")}, QSize(100, 80));
        layer(*made).movie->seconds = .5;
        const MovieLink link = *layer(*made).movie;
        QVERIFY(made->duplicateLayers({layer(*made).id}));
        QCOMPARE(*layer(*made, 0).movie, link);
        QCOMPARE(*layer(*made, 1).movie, link);
    }
};

QTEST_MAIN(TestMovieExport)
#include "TestMovieExport.moc"
