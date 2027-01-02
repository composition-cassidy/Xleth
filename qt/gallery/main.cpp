// The gallery of controls, for developers.
//   xleth-qt-gallery [theme]
//   xleth-qt-gallery --shots <folder> [theme...]   the whole table as pictures, one per theme, and ends
//   xleth-qt-gallery --measure <file>              turns one of 200 knobs for 20 seconds, writes the time between pictures, and ends
#include "Gallery.h"
#include "Theme.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QPainter>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>

static void mouse(QQuickWindow *window, QEvent::Type type, QPointF at, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, at, window->mapToGlobal(at), button, buttons, {});
    QCoreApplication::sendEvent(window, &event);
}

static const Specimen *live(const QQuickItem *in, int row)
{
    for (const QQuickItem *child : in->childItems()) {
        const auto *one = qobject_cast<const Specimen *>(child);
        if (one && one->property("row") == row && one->property("mode") == 0) return one;
        if (const Specimen *inside = live(child, row)) return inside;
    }
    return nullptr;
}

static void photograph(QQuickWindow *window, Gallery &gallery, const QDir &folder, const QStringList &themes)
{
    auto *table = window->findChild<QQuickItem *>("table");
    const double scale = window->effectiveDevicePixelRatio(), all = table->property("contentHeight").toDouble(), step = std::floor(table->height() / 8) * 8;
    QFile heights(folder.filePath("heights.json"));   // for electron.cjs, so that both tables have the same rows
    QJsonArray rows;
    for (const QVariant &row : Gallery::rows()) rows += row.toList()[2].toDouble();
    if (heights.open(QIODevice::WriteOnly)) heights.write(QJsonDocument(rows).toJson()), heights.close();
    for (const QString &theme : themes) {
        gallery.setTheme(theme);
        QImage picture(QSize(int(850 * scale), int(all * scale)), QImage::Format_RGB32);
        QPainter painter(&picture);
        for (double y = 0; y < all; y += step) {
            table->setProperty("contentY", y);
            QCoreApplication::processEvents();
            QImage part = window->grabWindow();
            part.setDevicePixelRatio(1);
            painter.drawImage(QPoint(0, int(y * scale)), part, QRect(0, int(40 * scale), picture.width(), int(std::min(step, all - y) * scale)));
        }
        painter.end();
        picture.setDevicePixelRatio(1);
        picture.save(folder.filePath(QString("qt-%1-%2.png").arg(theme).arg(scale * 100)));
    }
    // The small field to type in, over one of each.
    for (const int row : {1, 14, 19, 22}) {
        const QQuickItem *specimen = live(table, row);
        if (!specimen) continue;
        table->setProperty("contentY", specimen->mapToItem(window->contentItem(), {0, 0}).y() + table->property("contentY").toDouble() - 200);
        QCoreApplication::processEvents();
        auto *control = qobject_cast<Control *>(specimen->childItems()[0]);
        control->forceActiveFocus(Qt::TabFocusReason);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, {});
        QCoreApplication::sendEvent(window, &enter);
        QCoreApplication::processEvents();
        const QPointF at = control->mapToScene({-20, -20}) * scale;
        window->grabWindow().copy(QRect(at.toPoint(), QSize(int(160 * scale), int(160 * scale)))).save(folder.filePath(QString("typing-%1-%2.png").arg(row).arg(scale * 100)));
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, {});
        QCoreApplication::sendEvent(window, &escape);
    }
    QCoreApplication::exit();
}

static void measure(QQuickWindow *window, const QString &name)
{
    struct Run { QElapsedTimer clock; QList<double> gaps, work; qint64 last = 0, began = 0; int moved = 0; };
    auto *run = new Run;
    auto *knob = qobject_cast<Knob *>(window->findChild<QQuickItem *>("knobs")->childItems()[100]);
    const QPointF at = knob->mapToScene({28, 40});
    mouse(window, QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    run->clock.start();
    QObject::connect(window, &QQuickWindow::afterAnimating, window, [=] {
        if (run->clock.elapsed() > 20000) {
            QMetaObject::invokeMethod(qApp, [=] {
                QFile file(name);
                if (!file.open(QIODevice::WriteOnly)) return QCoreApplication::exit(1);
                const auto line = [&](const char *what, QList<double> all) {
                    std::sort(all.begin(), all.end());
                    const auto part = [&](double p) { return all[qsizetype(p * double(all.size() - 1))]; };
                    const auto over = [&](double ms) { return 100.0 * double(all.end() - std::upper_bound(all.begin(), all.end(), ms)) / double(all.size()); };
                    file.write(qPrintable(QString("%1: %2 pictures, middle %3 ms, 95 of 100 within %4 ms, 99 of 100 within %5 ms, worst %6 ms, over 17 ms %7%, over 25 ms %8%\r\n")
                        .arg(what).arg(all.size()).arg(part(0.5), 0, 'f', 2).arg(part(0.95), 0, 'f', 2).arg(part(0.99), 0, 'f', 2).arg(all.last(), 0, 'f', 2).arg(over(17), 0, 'f', 2).arg(over(25), 0, 'f', 2)));
                };
                file.write(qPrintable(QString("200 knobs, turning one. Screen %1 Hz, scale %2%, %3 x %4\r\n").arg(window->screen()->refreshRate(), 0, 'f', 0).arg(window->effectiveDevicePixelRatio() * 100).arg(window->width()).arg(window->height())));
                line("Between two pictures", run->gaps);
                line("Work for one picture", run->work);
                QCoreApplication::exit();
            }, Qt::QueuedConnection);
            return;
        }
        // The mouse goes up and down by 150 pixels, a new place before every picture.
        ++run->moved;
        mouse(window, QEvent::MouseMove, at - QPointF(0, 75 * std::sin(run->moved / 40.0)), Qt::NoButton, Qt::LeftButton);
        window->update();
    });
    QObject::connect(window, &QQuickWindow::beforeSynchronizing, window, [=] { run->began = run->clock.nsecsElapsed(); }, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::afterRendering, window, [=] { run->work += double(run->clock.nsecsElapsed() - run->began) / 1e6; }, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::frameSwapped, window, [=] {
        const qint64 now = run->clock.nsecsElapsed();
        if (run->last && run->moved > 60) run->gaps += double(now - run->last) / 1e6;   // without the start
        run->last = now;
    }, Qt::DirectConnection);
    window->update();
}

int main(int argc, char *argv[])
{
    if (!qEnvironmentVariableIsSet("QT_D3D_MAX_FRAME_LATENCY")) qputenv("QT_D3D_MAX_FRAME_LATENCY", "1");  // as the app
    QGuiApplication application(argc, argv);
    for (const char *weight : {"Regular", "Medium", "SemiBold"}) QFontDatabase::addApplicationFont(QString(":/fonts/Barlow-%1.ttf").arg(weight));
    QStringList args = application.arguments().mid(1);
    const QString task = args.value(0).startsWith("--") ? args.takeFirst() : QString();
    const QString target = task.isEmpty() ? QString() : args.takeFirst();
    Gallery gallery;
    gallery.setTheme(args.value(0, "xleth-default"));
    if (task == "--measure") gallery.setProperty("page", 1);
    QQmlApplicationEngine qml;
    qml.setInitialProperties({{"gallery", QVariant::fromValue(&gallery)}});
    qml.loadFromModule("XlethGallery", "GalleryWindow");
    if (qml.rootObjects().isEmpty()) return 1;
    auto *window = qobject_cast<QQuickWindow *>(qml.rootObjects().first());
    if (task == "--shots") QTimer::singleShot(500, window, [&] { photograph(window, gallery, QDir(target), args.isEmpty() ? QStringList{"xleth-default"} : args); });
    if (task == "--measure") QTimer::singleShot(1500, window, [&] { measure(window, target); });
    return application.exec();
}
