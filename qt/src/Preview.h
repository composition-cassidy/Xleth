#pragma once
#include "Project.h"
#include <QMutex>
#include <QQuickRhiItem>
#include <QTimer>
#include <vector>

// Draws the engine's newest picture as large as fits into the parent, in the middle, on whole screen pixels.
class Preview : public QQuickRhiItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(Project *project MEMBER m_project REQUIRED)
public:
    explicit Preview(QQuickItem *parent = nullptr);
    std::shared_ptr<Frames> frames() const { return m_project->frames(); }

    // For the tests: when pictures were picked up (steady clock, ns), and the one on screen now.
    struct Probe { QMutex mutex; bool on = false; std::vector<qint64> pickedUp; QByteArray shown; };
    std::shared_ptr<Probe> probe = std::make_shared<Probe>();

protected:
    QQuickRhiItemRenderer *createRenderer() override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;

private:
    void place();
    void look();
    Project *m_project = nullptr;
    QTimer m_idle;
    QMetaObject::Connection m_frameLoop;
};
