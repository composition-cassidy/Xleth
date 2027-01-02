#include "Frames.h"
#include <stdexcept>

Frames::Frames(const QJsonObject &memory)
    : name(memory["name"].toString()), m_memory(QNativeIpcKey(name, QNativeIpcKey::Type::Windows))
{
    if (!m_memory.attach(QSharedMemory::ReadOnly)) throw std::runtime_error(m_memory.errorString().toStdString());
    m_header = static_cast<const xleth::preview::Header *>(m_memory.constData());
    if (m_memory.size() < qsizetype(sizeof *m_header) || m_header->magic != xleth::preview::kMagic || m_header->version != xleth::preview::kVersion)
        throw std::runtime_error("the engine is from another version of XLETH");
}

qint64 Frames::read(QByteArray &to, xleth::preview::Picture &picture) const
{
    to.resize(m_memory.size() - xleth::preview::kHeaderBytes);
    const auto result = xleth::preview::read(m_memory.constData(), size_t(m_memory.size()), 0, to.data(), size_t(to.size()), picture);
    return result == xleth::preview::Read::New ? qint64(picture.frame) : -1;
}
