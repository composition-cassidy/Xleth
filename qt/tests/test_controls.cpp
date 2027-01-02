// The controls. Ported from ui/src/ui-kit/__tests__: interactionCore, format, arcBallistics (the knob), useValueDrag,
// valueControls, wheelOptOut, wheelScrollLatch and the button part of chromeControls.
#include "Button.h"
#include "TextField.h"
#include "Theme.h"
#include "ValueControl.h"
#include <QFontDatabase>
#include <QAccessible>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickView>
#include <QSignalSpy>
#include <QtQuick/private/qquickaccessibleattached_p.h>
#include <QtTest>
#include <limits>

constexpr double INF = std::numeric_limits<double>::infinity();
static const QString T(QChar(0x2009)), M(QChar(0x2212));
static const QStringList NOTES{"1/16", "1/8T", "1/8", "1/8D", "1/4"};
#define NEAR(a, b) QVERIFY2(std::abs((a) - (b)) < 1e-6, qPrintable(QString("%1 and not %2").arg(double(a), 0, 'g', 12).arg(double(b), 0, 'g', 12)))

static QString shown(double value, const QString &unit, const ValueFormat &format = {}) { return formatValue(value, unit, format).replace(T, "_").replace(M, "-"); }
static QString typed(const QString &text, const QString &unit)
{
    const auto value = parseValue(text, unit);
    return value ? QString::number(*value) : QString("no");
}

class Controls : public QObject {
    Q_OBJECT
    QQuickView view;
    QQuickItem *ground() { return view.contentItem(); }
    QList<double> changes, commits, cancels;

    template<class C> C *add(std::initializer_list<std::pair<const char *, QVariant>> properties, QSizeF size = {})
    {
        qDeleteAll(ground()->childItems());
        changes.clear(), commits.clear(), cancels.clear();
        auto *c = new C(ground());
        for (const auto &[name, value] : properties) if (!c->setProperty(name, value)) qFatal("no property %s", name);
        c->setPosition({200, 200});
        c->setSize(size.isEmpty() ? QSizeF(c->implicitWidth(), c->implicitHeight()) : size);
        if constexpr (std::is_base_of_v<ValueControl, C>) {
            connect(c, &ValueControl::change, this, [this](double v) { changes += v; });
            connect(c, &ValueControl::commit, this, [this](double v) { commits += v; });
            connect(c, &ValueControl::cancel, this, [this](double v) { cancels += v; });
        }
        forgetScroll();
        return c;
    }
    // 200 pixels for the whole way from 0 to 100, as in the React tests
    NumberBox *box(std::initializer_list<std::pair<const char *, QVariant>> more = {})
    {
        auto *b = add<NumberBox>({{"from", 0.0}, {"to", 100.0}, {"value", 50.0}, {"defaultValue", 25.0}, {"unit", "dB"}});
        for (const auto &[name, value] : more) b->setProperty(name, value);
        return b;
    }
    QPoint at;
    void press(QQuickItem *c, Qt::KeyboardModifiers m = {}) { at = c->mapToScene({c->width() / 2, c->height() / 2}).toPoint(); QTest::mousePress(&view, Qt::LeftButton, m, at); }
    void move(int x, int y, Qt::KeyboardModifiers m = {})
    {
        QMouseEvent event(QEvent::MouseMove, QPointF(at + QPoint(x, y)), view.mapToGlobal(QPointF(at + QPoint(x, y))), Qt::NoButton, Qt::LeftButton, m);
        QCoreApplication::sendEvent(&view, &event);
    }
    void release(int x = 0, int y = 0) { QTest::mouseRelease(&view, Qt::LeftButton, {}, at + QPoint(x, y)); }
    void twice(QQuickItem *c) { press(c); release(); QTest::mouseDClick(&view, Qt::LeftButton, {}, at); }
    void frame() { QSignalSpy drawn(&view, &QQuickWindow::afterAnimating); view.update(); QTRY_VERIFY(drawn.size() > 1 || (view.update(), false)); }
    bool wheel(QPointF where, int turned = 120, Qt::KeyboardModifiers m = {})
    {
        QWheelEvent event(where, view.mapToGlobal(where), {}, {0, turned}, Qt::NoButton, m, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&view, &event);
        return event.isAccepted();
    }
    bool wheel(QQuickItem *c, int turned = 120, Qt::KeyboardModifiers m = {}) { return wheel(c->mapToScene({c->width() / 2, c->height() / 2}), turned, m); }
    void key(Qt::Key k, Qt::KeyboardModifiers m = {}) { QTest::keyClick(&view, k, m); }
    TextField *field(QQuickItem *c) { for (QQuickItem *child : c->childItems()) if (auto *f = qobject_cast<TextField *>(child); f && f->isVisible()) return f; return nullptr; }
    void type(const QString &text) { for (QChar c : text) QTest::keyClick(&view, c.toLatin1()); }
    static QAccessibleInterface *reader(QObject *o) { return QAccessible::queryAccessibleInterface(o); }

private slots:
    void initTestCase()
    {
        QAccessible::setActive(true);
        for (const char *weight : {"Regular", "Medium", "SemiBold"}) QVERIFY(QFontDatabase::addApplicationFont(QString(":/fonts/Barlow-%1.ttf").arg(weight)) >= 0);
        view.resize(600, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        view.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&view));
    }

    // ── Scales, the drag and steps ──

    void linear()
    {
        const Scale s{Scale::Linear, -60, 0};
        QCOMPARE(s.toNorm(-30), 0.5); QCOMPARE(s.fromNorm(0.5), -30.0); QCOMPARE(s.fromNorm(2), 0.0); QCOMPARE(s.toNorm(-90), 0.0);
    }
    void skewed()
    {
        const Scale s{Scale::Skew, 0, 100, 0.4};
        NEAR(s.toNorm(25), std::pow(0.25, 0.4)); NEAR(s.fromNorm(s.toNorm(25)), 25);
        NEAR((Scale{Scale::Skew, 0, 10, 1}.fromNorm(0.3)), 3);
    }
    void logarithmic()
    {
        const Scale s{Scale::Log, 20, 20000};
        NEAR(s.fromNorm(0), 20); NEAR(s.fromNorm(1), 20000); NEAR(s.fromNorm(0.5), std::sqrt(20 * 20000)); NEAR(s.toNorm(632.4555320336759), 0.5);
    }
    void decibels()
    {
        const Scale s{Scale::Decibels};
        QCOMPARE(s.fromNorm(0), -INF); NEAR(s.fromNorm(0.75), 0); QCOMPARE(s.fromNorm(1), 12.0); QCOMPARE(s.toNorm(-INF), 0.0); QCOMPARE(s.toNorm(12), 1.0);
        for (double dB : {-60., -24., -6., 0., 3., 9.}) NEAR(s.fromNorm(s.toNorm(dB)), dB);
        QCOMPARE(s.clamp(-200), -INF); QCOMPARE(s.clamp(50), 12.0);
        QCOMPARE((Scale{Scale::Linear, 1, 100}.clamp(500)), 100.0); QCOMPARE((Scale{Scale::Linear, 1, 100}.clamp(-3)), 1.0);
    }
    void dragLaw()
    {
        const Scale s{Scale::Linear, 0, 100};
        Drag up(s, 50, 0, false);
        QCOMPARE(up.move(s, 200, 0, 100, false), 100.0); QCOMPARE(up.move(s, 200, 0, -100, false), 0.0); QCOMPARE(up.start, 50.0);
        const Scale wide{Scale::Linear, 0, 1000};
        QCOMPARE(Drag(wide, 0, 0, false).move(wide, 200, 0, 100, false), 500.0);
        NEAR(Drag(s, 50, 0, true).move(s, 200, 0, 100, true), 55);
        NEAR(Drag(s, 50, 0, true).move(s, 200, 0, 100, false), 55);   // began fine, stays fine
        Drag d(s, 0, 0, false);
        QCOMPARE(d.move(s, 200, 0, 100, false), 50.0);
        NEAR(d.move(s, 200, 0, 100, true), 50); NEAR(d.move(s, 200, 0, 200, true), 55);
        NEAR(d.move(s, 200, 0, 200, false), 55); QCOMPARE(d.move(s, 200, 0, 300, false), 100.0);
        QCOMPARE(Drag(s, 0, 0, false).move(s, 200, 1, 1.5, false), 1.0);
    }
    void steps()
    {
        const Scale s{Scale::Linear, 0, 100}, eight{Scale::Linear, 0, 8}, dB{Scale::Decibels};
        QCOMPARE(s.step(50, 1, 0, 0.01), 51.0); QCOMPARE(s.step(50, 10, 0, 0.01), 60.0); NEAR(s.step(50, -0.1, 0, 0.01), 49.9);
        QCOMPARE(eight.step(7, 10, 1, 0.01), 8.0); QCOMPARE(eight.step(0, -1, 1, 0.01), 0.0);
        QVERIFY(std::isfinite(dB.step(-INF, 1, 0, 0.01)) && dB.step(-INF, 1, 0, 0.01) < -80);
        QCOMPARE(onGrid(0.30000000000000004, 0.1), 0.3); QCOMPARE(onGrid(7.4, 5), 5.0);
    }

    // ── Writing and reading values ──

    void writes_data()
    {
        QTest::addColumn<double>("value"); QTest::addColumn<QString>("unit"); QTest::addColumn<QString>("text");
        const std::tuple<double, const char *, const char *> all[] = {
            {6, "dB", "6.0_dB"}, {-6, "dB", "-6.0_dB"}, {-0.0, "dB", "0.0_dB"}, {-0.04, "dB", "0.0_dB"}, {-0.4, "Hz", "0_Hz"}, {-0.4, "%", "0_%"},
            {-0.04, "ms", "0.0_ms"}, {-0.04, "ratio", "0.0 : 1"}, {-0.05, "dB", "-0.1_dB"}, {0, "dB", "0.0_dB"}, {-6.04, "dB", "-6.0_dB"}, {-6.05, "dB", "-6.1_dB"},
            {12.34, "dB", "12.3_dB"}, {-96, "dB", "-96.0_dB"}, {1.05, "dB", "1.1_dB"}, {-INF, "dB", "-inf_dB"}, {INF, "dB", "inf_dB"},
            {20, "Hz", "20_Hz"}, {455, "Hz", "455_Hz"}, {455.4, "Hz", "455_Hz"}, {455.5, "Hz", "456_Hz"}, {999.4, "Hz", "999_Hz"}, {1000, "Hz", "1.00_kHz"},
            {5490, "Hz", "5.49_kHz"}, {5494, "Hz", "5.49_kHz"}, {5495, "Hz", "5.50_kHz"}, {20000, "Hz", "20.00_kHz"}, {999.5, "Hz", "1.00_kHz"},
            {999.99, "Hz", "1.00_kHz"}, {-1250, "Hz", "-1.25_kHz"}, {-12, "Hz", "-12_Hz"},
            {0, "ms", "0.0_ms"}, {12.5, "ms", "12.5_ms"}, {12.54, "ms", "12.5_ms"}, {99.9, "ms", "99.9_ms"}, {100, "ms", "100_ms"}, {250.4, "ms", "250_ms"},
            {250.5, "ms", "251_ms"}, {1250, "ms", "1250_ms"}, {99.95, "ms", "100_ms"}, {99.99, "ms", "100_ms"}, {99.94, "ms", "99.9_ms"},
            {0, "%", "0_%"}, {70, "%", "70_%"}, {70.4, "%", "70_%"}, {70.5, "%", "71_%"}, {100, "%", "100_%"}, {-25, "%", "-25_%"},
            {4, "ratio", "4.0 : 1"}, {2.5, "ratio", "2.5 : 1"}, {20, "ratio", "20.0 : 1"}, {4.04, "ratio", "4.0 : 1"}, {4.05, "ratio", "4.1 : 1"}, {INF, "ratio", "inf : 1"},
            {qQNaN(), "dB", "—"}, {1e-7, "dB", "0.0_dB"}, {-1e-7, "dB", "0.0_dB"}, {3, "s", "3_s"}, {3.25, "s", "3.3_s"}, {75, "s", "1:15"}, {59.95, "s", "1:00"},
            {192, "kbps", "192_kbps"}, {-14.2, "LUFS", "-14.2_LUFS"}, {-3, "", "-3"}, {0.25, "", "0.25"}};
        for (const auto &[value, unit, text] : all) QTest::addRow("%.17g %s", value, unit) << value << QString(unit) << QString(text);
    }
    void writes()
    {
        QFETCH(double, value); QFETCH(QString, unit); QFETCH(QString, text);
        QCOMPARE(shown(value, unit), text);
    }
    void writesAsAsked()
    {
        QCOMPARE(shown(3, "dB", {-1, true}), "+3.0_dB"); QCOMPARE(shown(-3, "dB", {-1, true}), "-3.0_dB"); QCOMPARE(shown(0, "dB", {-1, true}), "0.0_dB");
        QCOMPARE(shown(2.675, "dB", {2}), "2.68_dB"); QCOMPARE(shown(-6.04, "dB", {2}), "-6.04_dB"); QCOMPARE(shown(455, "Hz", {1}), "455.0_Hz"); QCOMPARE(shown(5490, "Hz", {0}), "5.49_kHz");
        QCOMPARE(shown(-6, "dB", {-1, false, true}), "-6.0"); QCOMPARE(shown(5490, "Hz", {-1, false, true}), "5.49"); QCOMPARE(shown(4, "ratio", {-1, false, true}), "4.0");
    }
    void reads_data()
    {
        QTest::addColumn<QString>("text"); QTest::addColumn<QString>("unit"); QTest::addColumn<QString>("value");
        const std::tuple<QString, const char *, const char *> all[] = {
            {"-6", "dB", "-6"}, {"-6 dB", "dB", "-6"}, {M + "6.5dB", "dB", "-6.5"}, {"+3", "dB", "3"}, {"  0 DB ", "dB", "0"}, {"-inf", "dB", "-inf"}, {M + "inf dB", "dB", "-inf"},
            {"-∞", "dB", "-inf"}, {"abc", "dB", "no"}, {"", "dB", "no"}, {"6 Hz", "dB", "no"}, {"--6", "dB", "no"}, {"inf", "dB", "no"}, {M + "6.0" + T + "dB", "dB", "-6"},
            {"440", "Hz", "440"}, {"440 Hz", "Hz", "440"}, {"5k", "Hz", "5000"}, {"5K", "Hz", "5000"}, {"1.2 kHz", "Hz", "1200"}, {"5.49 kHz", "Hz", "5490"}, {".5k", "Hz", "500"},
            {"20hz", "Hz", "20"}, {"k", "Hz", "no"}, {"5 dB", "Hz", "no"}, {"hz", "Hz", "no"}, {"-inf", "Hz", "no"},
            {"250", "ms", "250"}, {"12.5 ms", "ms", "12.5"}, {"0.5 s", "ms", "500"}, {"2s", "ms", "2000"}, {"70", "%", "70"}, {"70" + T + "%", "%", "70"}, {"7x", "%", "no"},
            {"4", "ratio", "4"}, {"4:1", "ratio", "4"}, {"4.0 : 1", "ratio", "4"}, {"8:2", "ratio", "4"}, {"inf : 1", "ratio", "inf"}, {"inf", "ratio", "inf"}, {"4:0", "ratio", "no"},
            {"1:15", "s", "75"}, {"3 s", "s", "3"}, {"0.5", "", "0.5"}, {"1 2", "", "no"}};
        for (const auto &[text, unit, value] : all) QTest::addRow("'%s' %s", qPrintable(text), unit) << text << QString(unit) << QString(value);
    }
    void reads()
    {
        QFETCH(QString, text); QFETCH(QString, unit); QFETCH(QString, value);
        QCOMPARE(typed(text, unit), value);
    }
    void readsNotes()
    {
        for (const char *text : {"1/8d", "1/8 dotted", "1/8.", "1/8D"}) QCOMPARE(parseLabel(text, NOTES), 3);
        for (const char *text : {"1/8T", "1/8 triplet", "1/8 trip"}) QCOMPARE(parseLabel(text, NOTES), 1);
        for (const char *text : {"1/32", "1/0", "eighth", ""}) QVERIFY(!parseLabel(text, NOTES));
        QCOMPARE(parseLabel("SAW", {"Sine", "Saw"}), 1);
    }

    // ── Dragging ──

    void oneChangePerPictureAndOneCommit()
    {
        auto *b = box();
        press(b);
        move(20, 0); move(40, 0); move(60, 0);
        QVERIFY(changes.isEmpty());              // nothing until the next picture
        QCOMPARE(b->shown(), 80.0);              // but the control shows it
        QCOMPARE(b->value(), 50.0);
        QTRY_COMPARE(changes, QList<double>{80});
        release(60);
        QCOMPARE(commits, QList<double>{80}); QCOMPARE(changes.size(), 1);
        QVERIFY(!b->dragging());
        frame();
        QCOMPARE(changes.size(), 1);             // nothing left over
    }
    void aClickIsNoEdit()
    {
        press(box()); release();
        QVERIFY(commits.isEmpty() && changes.isEmpty());
    }
    void fine()
    {
        press(box(), Qt::ShiftModifier); move(100, 0, Qt::ShiftModifier); release(100);
        QCOMPARE(commits.size(), 1); NEAR(commits[0], 55);
    }
    void ownDistance()
    {
        auto *b = box(); b->setProperty("sweep", 400.0);
        press(b); move(100, 0); release(100);
        QCOMPARE(commits, QList<double>{75});
    }
    void cursorStaysDuringADrag()
    {
        auto *b = box();
        press(b); QVERIFY(QGuiApplication::overrideCursor() && QGuiApplication::overrideCursor()->shape() == Qt::SizeHorCursor);
        move(150, 200); release(150); QVERIFY(!QGuiApplication::overrideCursor());
        press(b); key(Qt::Key_Escape); QVERIFY(!QGuiApplication::overrideCursor()); release();
        press(b); delete b; QVERIFY(!QGuiApplication::overrideCursor()); release();
    }
    void escapeTakesItBack()
    {
        auto *b = box();
        press(b); move(50, 0);
        QTRY_COMPARE(changes, QList<double>{75});
        key(Qt::Key_Escape);
        QCOMPARE(changes, (QList<double>{75, 50})); QCOMPARE(cancels, QList<double>{50}); QCOMPARE(b->shown(), 50.0);
        move(80, 0); release(80);
        QVERIFY(commits.isEmpty()); QCOMPARE(changes.size(), 2);
    }
    void otherEndsOfADrag()
    {
        auto *b = box();
        press(b); move(50, 0); QVERIFY(ValueControl::cancelDrag()); QVERIFY(!ValueControl::cancelDrag()); release(50);   // undo, or XLETH loses focus
        press(b); move(50, 0); b->setEnabled(false); QVERIFY(!b->dragging()); release(50);
        QVERIFY(commits.isEmpty()); QCOMPARE(cancels, (QList<double>{50, 50}));
    }
    void resets()
    {
        auto *b = box();
        press(b, Qt::ControlModifier);
        QCOMPARE(changes, QList<double>{25}); QCOMPARE(commits, QList<double>{25}); QVERIFY(!b->dragging());
        release();
        b = box({{"defaultValue", qQNaN()}});
        press(b, Qt::ControlModifier); release();
        QCOMPARE(commits, QList<double>{0});     // no default: the minimum
        b = box();
        QSignalSpy own(b, &ValueControl::reset);
        press(b, Qt::ControlModifier); release();
        QCOMPARE(own.size(), 1); QVERIFY(commits.isEmpty());
    }
    void disabled()
    {
        auto *b = box({{"enabled", false}});
        press(b); move(50, 0); release(50); press(b, Qt::ControlModifier); release(); twice(b); wheel(b); key(Qt::Key_Up);
        frame();
        QVERIFY(changes.isEmpty() && commits.isEmpty() && !field(b)); QVERIFY(!b->hasActiveFocus());
        QVERIFY(reader(b)->state().disabled);
    }
    void wayToGo_data()
    {
        QTest::addColumn<int>("dx"); QTest::addColumn<int>("dy"); QTest::addColumn<double>("moved");
        QTest::newRow("knob: up, 180 pixels") << 0 << -18 << 0.1;
        QTest::newRow("box: right, 200 pixels") << 20 << 0 << 0.1;
        QTest::newRow("slider: with the pointer") << 20 << 0 << 0.1;
        QTest::newRow("fader: with the pointer") << 0 << -20 << 0.1;
        QTest::newRow("heavy slider") << 30 << 0 << 0.1;
    }
    void wayToGo()
    {
        QFETCH(int, dx); QFETCH(int, dy); QFETCH(double, moved);
        const QString row = QTest::currentDataTag();
        ValueControl *c;
        if (row.startsWith("knob")) c = add<Knob>({{"value", 0.5}});
        else if (row.startsWith("box")) c = add<NumberBox>({{"value", 0.5}});
        else if (row.startsWith("fader")) c = add<Fader>({{"value", 0.5}, {"curve", 0}}, {28, 212});
        else c = add<Slider>({{"value", 0.5}, {"weight", row.startsWith("heavy") ? 1.5 : 1.0}}, {212, 24});
        press(c); move(dx, dy); release(dx, dy);
        QCOMPARE(commits.size(), 1); NEAR(commits[0], 0.5 + moved);
    }

    // ── Wheel and keys ──

    void wheelSteps()
    {
        auto *b = box();
        QVERIFY(wheel(b)); QCOMPARE(commits.last(), 51.0);
        QVERIFY(wheel(b, -100, Qt::ShiftModifier)); NEAR(commits.last(), 49.9);
        QCOMPARE(changes, commits);
        QVERIFY(!wheel(b, 120, Qt::ControlModifier)); QCOMPARE(commits.size(), 2);   // zooms the panel
        b->setValue(100);
        QVERIFY(wheel(b)); QCOMPARE(commits.size(), 2);   // at the end: nothing changes, and the list does not scroll either
    }
    void wheelOff()
    {
        auto *b = box({{"wheel", false}});
        QVERIFY(!wheel(b)); QVERIFY(commits.isEmpty()); QVERIFY(!b->hintMods().contains("Wheel"));
        forgetScroll();
        b->setProperty("wheel", true);
        QVERIFY(wheel(b)); QCOMPARE(commits.size(), 1); QVERIFY(b->hintMods().contains("Wheel: step"));
        b->setProperty("hintMods", "M"); QCOMPARE(b->hintMods(), "M");
    }
    void aScrollPassesOver()
    {
        auto *b = box();
        QVERIFY(!wheel(QPointF(20, 20)));
        for (int i = 0; i < 5; ++i) { QTest::qWait(100); QVERIFY(!wheel(b)); }
        QVERIFY(commits.isEmpty());
        QTest::qWait(400);
        QVERIFY(wheel(b)); QTest::qWait(50); QVERIFY(wheel(b));   // and stepping it is no scroll
        QCOMPARE(commits.size(), 2);
    }
    void keys()
    {
        auto *b = box();
        b->forceActiveFocus();
        const std::tuple<Qt::Key, Qt::KeyboardModifiers, double> all[] = {{Qt::Key_Up, {}, 51}, {Qt::Key_Down, Qt::ShiftModifier, 40}, {Qt::Key_Right, {}, 51},
            {Qt::Key_Left, {}, 49}, {Qt::Key_PageUp, {}, 60}, {Qt::Key_PageDown, {}, 40}};
        for (const auto &[k, m, value] : all) { key(k, m); QCOMPARE(commits.last(), value); }
        const auto before = commits.size();
        key(Qt::Key_Home); key(Qt::Key_End); key(Qt::Key_Space); key(Qt::Key_Up, Qt::ControlModifier); key(Qt::Key_Up, Qt::AltModifier);
        QCOMPARE(commits.size(), before); QVERIFY(!field(b));
        b = box({{"to", 8.0}, {"value", 3.0}, {"step", 1.0}});
        b->forceActiveFocus(); key(Qt::Key_Up); QCOMPARE(commits.last(), 4.0);
        auto *f = add<Fader>({{"value", 0.0}}, {28, 160});
        f->forceActiveFocus(); key(Qt::Key_Up); QVERIFY(commits.last() > 0); key(Qt::Key_PageDown); QVERIFY(commits.last() < 0);
        f->setValue(-INF); key(Qt::Key_Up); QVERIFY(std::isfinite(commits.last()));
    }

    // ── Typing ──

    void typesAValue()
    {
        auto *b = box({{"from", -96.0}, {"to", 12.0}, {"value", 0.0}, {"defaultValue", 0.0}});
        twice(b);
        TextField *f = field(b);
        QVERIFY(f && f->typing()); QCOMPARE(f->text(), "0.0" + T + "dB");
        key(Qt::Key_Up); QVERIFY(commits.isEmpty());
        type("-6 dB");                           // all of it was selected, so this replaces it
        QCOMPARE(f->text(), "-6 dB");
        key(Qt::Key_Return);
        QCOMPARE(changes, QList<double>{-6}); QCOMPARE(commits, QList<double>{-6}); QVERIFY(!field(b) && b->hasActiveFocus());
    }
    void typesFromTheKeyboard()
    {
        for (Qt::Key k : {Qt::Key_Return, Qt::Key_F2}) {
            auto *b = box();
            b->forceActiveFocus(); key(k); QVERIFY(field(b));
            type("999"); key(Qt::Key_Enter); QCOMPARE(commits, QList<double>{100});
        }
        auto *k = add<Knob>({{"curve", int(ValueControl::Log)}, {"from", 20.0}, {"to", 20000.0}, {"value", 440.0}, {"unit", "Hz"}});
        twice(k); type("5k"); key(Qt::Key_Return); QCOMPARE(commits.size(), 1); NEAR(commits[0], 5000);
    }
    void refusesWhatIsNoValue()
    {
        auto *b = box();
        twice(b); type("loud"); key(Qt::Key_Return);
        QVERIFY(field(b) && field(b)->invalid()); QVERIFY(commits.isEmpty());
        type("x"); QVERIFY(!field(b)->invalid());
        key(Qt::Key_Escape); QVERIFY(!field(b) && b->hasActiveFocus()); QVERIFY(commits.isEmpty());
    }
    void leavingTheField()
    {
        auto *b = box();
        twice(b); type("20"); QTest::mouseClick(&view, Qt::LeftButton, {}, {20, 20});
        QVERIFY(!field(b)); QCOMPARE(commits, QList<double>{20}); QVERIFY(!b->hasActiveFocus());
        twice(b); type("nope"); QTest::mouseClick(&view, Qt::LeftButton, {}, {20, 20});
        QVERIFY(!field(b)); QCOMPARE(commits.size(), 1);
        twice(b); press(field(b)); move(50, 0); release(50);
        QVERIFY(field(b)); QCOMPARE(commits.size(), 1);   // marks text, turns nothing
        key(Qt::Key_Escape);
    }
    void openingAndClosingChangesNothing()
    {
        auto *b = box({{"value", 50.04}});
        twice(b); key(Qt::Key_Return); QVERIFY(commits.isEmpty());   // and does not round it to the 50.0 it says
        b->setProperty("inherited", true);
        twice(b); key(Qt::Key_Return); QCOMPARE(commits, QList<double>{50.04});
    }
    void noteLengths()
    {
        auto *k = add<Knob>({{"label", "Time"}, {"labels", NOTES}, {"value", 2.0}});
        QCOMPARE(k->valueText(), "1/8");
        k->forceActiveFocus(); key(Qt::Key_Up); QCOMPARE(commits.last(), 3.0);
        twice(k); QCOMPARE(field(k)->text(), "1/8"); type("1/8d"); key(Qt::Key_Return); QCOMPARE(commits.last(), 3.0);
        press(k); move(0, -50); release(0, -50); QCOMPARE(commits.last(), 3.0);   // whole steps
    }
    void ownWords()
    {
        QQmlEngine engine;
        QQmlComponent c(&engine);
        c.setData("import Xleth\nKnob { from: -1; value: 0.3; defaultValue: 0; label: 'Pan'; bipolar: true; hideLabel: true; hideValue: true\n"
                  "format: v => 'R ' + Math.round(v * 100); parse: text => parseFloat(text.slice(1)) / 100 }", {});
        std::unique_ptr<QObject> made(c.create());
        QVERIFY2(made, qPrintable(c.errorString()));
        auto *k = qobject_cast<Knob *>(made.get());
        k->setParentItem(ground()); k->setSize({56, 40}); k->setPosition({300, 300});
        QCOMPARE(k->valueText(), "R 30"); QCOMPARE(k->implicitHeight(), 40.0);
        QSignalSpy commit(k, &ValueControl::commit);
        twice(k); QCOMPARE(field(k)->text(), "R 30"); type("R 50"); key(Qt::Key_Return); QCOMPARE(commit.takeFirst()[0].toDouble(), 0.5);
        twice(k); type("x"); key(Qt::Key_Return); QVERIFY(field(k)->invalid()); key(Qt::Key_Escape); QVERIFY(commit.isEmpty());
    }

    // ── What a screen reader gets ──

    void readOut()
    {
        auto *k = add<Knob>({{"label", "Attack"}, {"from", 0.1}, {"to", 100.0}, {"value", 10.0}, {"unit", "ms"}, {"hint", "How fast"}});
        QAccessibleInterface *r = reader(k);
        QVERIFY(r); QCOMPARE(r->role(), QAccessible::Slider); QCOMPARE(r->text(QAccessible::Name), "Attack"); QCOMPARE(r->text(QAccessible::Value), "10.0" + T + "ms");
        QCOMPARE(r->text(QAccessible::Description), "How fast");
        QVERIFY(r->state().focusable);
        QAccessibleValueInterface *v = r->valueInterface();
        QCOMPARE(v->currentValue().toDouble(), 10.0); QCOMPARE(v->minimumValue().toDouble(), 0.1); QCOMPARE(v->maximumValue().toDouble(), 100.0);
        v->setCurrentValue(50.0); QCOMPARE(commits, QList<double>{50});
        auto *f = add<Fader>({{"label", "Track 1 level"}, {"value", -INF}}, {28, 160});
        QCOMPARE(reader(f)->text(QAccessible::Value), M + "inf" + T + "dB"); QCOMPARE(reader(f)->valueInterface()->currentValue().toDouble(), -96.0);
        twice(f); QCOMPARE(reader(field(f)->childItems()[0])->role(), QAccessible::EditableText); QCOMPARE(reader(field(f)->childItems()[0])->text(QAccessible::Name), "Track 1 level");
        key(Qt::Key_Escape);
        auto *t = add<Toggle>({{"text", "Mute"}, {"on", true}});
        QCOMPARE(reader(t)->text(QAccessible::Name), "Mute"); QVERIFY(reader(t)->state().checkable && reader(t)->state().checked);
        auto *i = add<IconButton>({{"icon", "play"}, {"label", "Play"}});
        QCOMPARE(reader(i)->role(), QAccessible::Button); QCOMPARE(reader(i)->text(QAccessible::Name), "Play"); QVERIFY(!reader(i)->state().checkable);
        auto *c = add<CheckBox>({{"text", "Snap"}, {"mixed", true}});
        QCOMPARE(reader(c)->role(), QAccessible::CheckBox); QCOMPARE(reader(c)->text(QAccessible::Name), "Snap"); QVERIFY(reader(c)->state().checkStateMixed);
        auto *x = add<TextField>({{"label", "Name"}, {"text", "Lead"}});
        QAccessibleInterface *inner = reader(x->childItems()[0]);
        QCOMPARE(inner->text(QAccessible::Name), "Name"); QCOMPARE(inner->text(QAccessible::Value), "Lead"); QVERIFY(!inner->state().invisible && inner->state().focusable);
    }
    void untouchedOnes()
    {
        // Dimmed while it still shows its default. Seen in the picture, which is the only place it exists.
        const auto inked = [&](std::initializer_list<std::pair<const char *, QVariant>> p) {
            auto *b = add<NumberBox>({{"from", -24.0}, {"to", 24.0}, {"unit", "dB"}, {"hideLabel", true}, {"fill", false}});
            for (const auto &[name, value] : p) b->setProperty(name, value);
            QTest::mouseMove(&view, {5, 5}); QTest::qWait(50);
            const QImage image = view.grabWindow();
            const QColor ink = Theme::get().colour("ui-ink");
            for (int y = 200; y < 224; ++y) for (int x = 200; x < 272; ++x)
                if (const QColor c = image.pixelColor(x, y); qAbs(c.red() - ink.red()) + qAbs(c.green() - ink.green()) + qAbs(c.blue() - ink.blue()) < 12) return true;
            return false;
        };
        QVERIFY(!inked({{"value", 0.0}, {"defaultValue", 0.0}})); QVERIFY(inked({{"value", -3.1}, {"defaultValue", 0.0}}));
        QVERIFY(!inked({{"value", -0.000001}, {"defaultValue", 0.0}})); QVERIFY(inked({{"value", -24.0}}));
    }

    // ── Buttons, text ──

    void buttons()
    {
        auto *b = add<Button>({{"text", "Add track"}, {"size", int(Control::Small)}});
        QSignalSpy clicked(b, &Button::clicked);
        QCOMPARE(b->height(), 24.0);
        press(b); QCOMPARE(clicked.size(), 0); release(); QCOMPARE(clicked.size(), 1);
        press(b); move(300, 0); release(300); QCOMPARE(clicked.size(), 1);   // let go somewhere else
        key(Qt::Key_Return); QCOMPARE(clicked.size(), 2);
        reader(b)->actionInterface()->doAction(QAccessibleActionInterface::pressAction()); QCOMPARE(clicked.size(), 3);
        b->setEnabled(false); press(b); release(); QCOMPARE(clicked.size(), 3);
        for (QQuickItem *c : {static_cast<QQuickItem *>(add<Toggle>({{"text", "Mute"}})), static_cast<QQuickItem *>(add<CheckBox>({{"text", "Mute"}}))}) Q_UNUSED(c)
        auto *t = add<Toggle>({{"text", "Mute"}});
        QSignalSpy toggled(t, &Button::toggled);
        press(t); release(); QCOMPARE(toggled.takeFirst()[0].toBool(), true); QCOMPARE(t->property("on").toBool(), false);   // the panel decides
        t->setProperty("on", true); press(t); release(); QCOMPARE(toggled.takeFirst()[0].toBool(), false);
        auto *c = add<CheckBox>({{"text", "Snap to grid"}});
        QSignalSpy checked(c, &Button::toggled);
        QTest::mouseClick(&view, Qt::LeftButton, {}, c->mapToScene({c->width() - 4, 12}).toPoint()); QCOMPARE(checked.takeFirst()[0].toBool(), true);   // on its words
    }
    void text()
    {
        auto *x = add<TextField>({{"label", "Name"}});
        QSignalSpy edited(x, &TextField::edited), accepted(x, &TextField::accepted);
        press(x); release(); QVERIFY(x->typing());
        type("Lead"); QCOMPARE(x->text(), "Lead"); QCOMPARE(edited.size(), 4);
        key(Qt::Key_Return); QCOMPARE(accepted.size(), 1);
        QTest::mouseClick(&view, Qt::LeftButton, {}, {20, 20}); QVERIFY(!x->typing());
        x->forceActiveFocus(Qt::TabFocusReason); QVERIFY(x->typing());
        x->setEnabled(false); press(x); release(); QVERIFY(!x->typing());
    }
    void tabGoesThroughThem()
    {
        auto *k = add<Knob>({{"label", "A"}});
        auto *x = new TextField(ground()); x->setPosition({10, 10}); x->setSize({100, 28});
        auto *b = new Button(ground()); b->setPosition({10, 60}); b->setSize({50, 28});
        k->forceActiveFocus(Qt::TabFocusReason);
        key(Qt::Key_Tab); QVERIFY(x->typing());
        key(Qt::Key_Tab); QVERIFY(b->hasActiveFocus());
        key(Qt::Key_Backtab, Qt::ShiftModifier); key(Qt::Key_Backtab, Qt::ShiftModifier); QVERIFY(k->hasActiveFocus());
    }
};
QTEST_MAIN(Controls)
#include "test_controls.moc"
