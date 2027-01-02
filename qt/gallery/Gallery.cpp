#include "Gallery.h"
#include "Button.h"
#include "Settings.h"
#include "Theme.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>

const QJsonArray &Specimen::all()
{
    static const QJsonArray rows = [] {
        QFile file(":/gallery/specimens.json");
        return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).array() : QJsonArray();
    }();
    return rows;
}

Control *Specimen::make(const QJsonArray &specimen, QQuickItem *parent)
{
    const QString kind = specimen[0].toString();
    const QVariantMap properties = specimen[2].toObject().toVariantMap();
    Control *c = kind == "Knob" ? new Knob(parent) : kind == "NumberBox" ? new NumberBox(parent) : kind == "Slider" ? new Slider(parent) : kind == "Fader" ? static_cast<Control *>(new Fader(parent))
        : kind == "Button" ? new Button(parent) : kind == "IconButton" ? new IconButton(parent) : kind == "Toggle" ? new Toggle(parent) : kind == "CheckBox" ? static_cast<Control *>(new CheckBox(parent)) : new TextField(parent);
    static const QVariantMap words{{"sm", Control::Small}, {"md", Control::Medium}, {"lg", Control::Large}, {"ghost", Button::Ghost}, {"primary", Button::Primary},
        {"danger", Button::Danger}, {"inf", INFINITY}, {"-inf", -INFINITY}};
    for (auto it = properties.begin(); it != properties.end(); ++it)
        if (!c->setProperty(qPrintable(it.key()), it.key() == "text" ? it.value() : words.value(it.value().toString(), it.value()))) qCritical("%s has no property %s", qPrintable(kind), qPrintable(it.key()));
    if (auto *v = qobject_cast<ValueControl *>(c)) {
        connect(v, &ValueControl::change, v, &ValueControl::setValue);
        connect(v, &ValueControl::commit, v, &ValueControl::setValue);
    }
    if (auto *b = qobject_cast<Button *>(c)) connect(b, &Button::toggled, b, [b](bool on) { b->setProperty("mixed", false); b->setProperty("on", on); });
    return c;
}

void Specimen::componentComplete()
{
    QQuickItem::componentComplete();
    Control *c = make(all()[m_row].toArray(), this);
    if (m_mode == 5) c->setEnabled(false);
    else c->setProperty("look", m_mode);
    if (m_mode == 0) return;
    c->setAcceptedMouseButtons(Qt::NoButton);    // a picture of a state, not something to use
    c->setActiveFocusOnTab(false);
}

Gallery::Gallery()
{
    const QString electron = qEnvironmentVariable("APPDATA") + "/xleth-ui";
    m_folders = {electron + "/themes"};
    m_themes = Theme::themes(m_folders);
}

QString Gallery::theme() const { return Theme::get().slug(); }

void Gallery::setTheme(const QString &slug)
{
    m_note = Theme::get().use(slug, m_folders);
    emit themeChanged();
}

QVariantList Gallery::rows()
{
    QVariantList rows;
    for (const QJsonValue &one : Specimen::all()) {
        const std::unique_ptr<Control> c(Specimen::make(one.toArray(), nullptr));
        rows += QVariant(QVariantList{one[0].toString(), one[1].toString(), (c->height() > 0 ? c->height() : c->implicitHeight()) + 16});
    }
    return rows;
}
