#include "Theme.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

// One step of the grey ramp, in points of lightness: ui/src/theming/tokens/neutralRamp.ts
static QColor lighter(const QColor &base, double points)
{
    return QColor::fromHslF(std::max(0.0f, base.hslHueF()), base.hslSaturationF(), std::clamp(base.lightnessF() + float(points / 100), 0.0f, 1.0f));
}

Theme::Theme(QObject *parent) : QObject(parent)
{
    QFile file(":/theme/xleth-default.json");
    if (!file.open(QIODevice::ReadOnly)) qFatal("the default theme is missing");
    const QJsonObject tokens = QJsonDocument::fromJson(file.readAll()).object()["tokens"].toObject();
    const auto token = [&](const char *name) { return QColor(tokens[name].toString()); };
    ground = token("--theme-bg-primary");
    surface = token("--theme-bg-surface");
    text = token("--theme-text");
    accent = token("--theme-accent");
    danger = token("--theme-danger");
    control = lighter(surface, 9.412);      // g3
    divider = lighter(surface, 16.471);     // g4
    mutedText = lighter(text, -19.608);     // ink-2
}
