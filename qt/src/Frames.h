#pragma once
#include "video/PreviewMemory.h"
#include <QJsonObject>
#include <QSharedMemory>
#include <atomic>

// The engine's preview pictures (ENGINE_API.md, "Preview pictures").
struct Frames {
    // Throws std::runtime_error when the memory cannot be used.
    explicit Frames(const QJsonObject &memory);
    qint64 newest() const { return qint64(m_header->newest.load(std::memory_order_acquire)); }
    // Copies the newest picture to `to`. Returns its number, or -1 when the engine overtook the copy.
    qint64 read(QByteArray &to, xleth::preview::Picture &picture) const;

    const QString name;
    std::atomic<qint64> drawn = 0;  // the picture the preview shows now

private:
    QSharedMemory m_memory;
    const xleth::preview::Header *m_header;
};
