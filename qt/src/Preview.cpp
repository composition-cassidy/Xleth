#include "Preview.h"
#include "Frames.h"
#include "Theme.h"
#include <QFile>
#include <QQuickWindow>
#include <chrono>
#include <rhi/qrhi.h>

static QShader shader(const QString &name)
{
    QFile file(name);
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader();
}

class PreviewRenderer : public QQuickRhiItemRenderer {
public:
    explicit PreviewRenderer(std::shared_ptr<Preview::Probe> probe) : m_probe(std::move(probe)) {}

protected:
    // Runs again whenever Qt gives this item a new target: another size, or the graphics device was lost.
    void initialize(QRhiCommandBuffer *) override
    {
        if (m_rhi != rhi()) { m_pipeline.reset(); m_bindings.reset(); m_texture.reset(); m_sampler.reset(); m_uniforms.reset(); m_rhi = rhi(); }
        m_redraw = true;
        if (m_pipeline) return;
        m_uniforms.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 64));
        m_uniforms->create();
        // At 1:1 this reads the exact middle of each pixel, so nothing is blended.
        m_sampler.reset(m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        m_sampler->create();
        m_texture.reset(m_rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1)));
        m_texture->create();
        m_bindings.reset(m_rhi->newShaderResourceBindings());
        m_bindings->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage, m_uniforms.get()),
                                 QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_texture.get(), m_sampler.get())});
        m_bindings->create();
        m_pipeline.reset(m_rhi->newGraphicsPipeline());
        m_pipeline->setShaderStages({{QRhiShaderStage::Vertex, shader(":/preview.vert.qsb")}, {QRhiShaderStage::Fragment, shader(":/preview.frag.qsb")}});
        m_pipeline->setVertexInputLayout({});
        m_pipeline->setShaderResourceBindings(m_bindings.get());
        m_pipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
        m_pipeline->create();
        m_newDevice = true;
    }

    void synchronize(QQuickRhiItem *item) override
    {
        m_frames = static_cast<Preview *>(item)->frames();
        if (const QColor ground = Theme::get().colour("ui-g0"); ground != m_ground) { m_ground = ground; m_redraw = true; }
    }

    void render(QRhiCommandBuffer *cb) override
    {
        // Read here, on the render thread, so the picture is as new as it can be. Without an engine the last one stays.
        bool fresh = false;
        if (m_frames && m_frames->newest() != m_frames->drawn) {
            QByteArray &copy = m_copies[m_next ^= 1];  // QRhi may still hold the other one
            xleth::preview::Picture picture;
            if (const qint64 number = m_frames->read(copy, picture); number >= 0) {
                fresh = true;
                m_size = QSize(int(picture.width), int(picture.height));
                m_stride = picture.stride;
                copy.truncate(qsizetype(picture.stride) * picture.height);
                m_frames->drawn = number;
                const QMutexLocker lock(&m_probe->mutex);
                if (m_probe->on) { m_probe->pickedUp.push_back(std::chrono::steady_clock::now().time_since_epoch().count()); m_probe->shown = copy; }
            } else {
                m_next ^= 1;  // the engine overtook the copy. The next frame tries again
            }
        }
        if (!fresh && !m_redraw) return;  // the target keeps what was drawn last
        m_redraw = false;

        QRhiResourceUpdateBatch *u = m_rhi->nextResourceUpdateBatch();
        if (m_newDevice) u->updateDynamicBuffer(m_uniforms.get(), 0, 64, m_rhi->clipSpaceCorrMatrix().constData());
        if (fresh && m_texture->pixelSize() != m_size) { m_texture->setPixelSize(m_size); m_texture->create(); }
        const QByteArray &pixels = m_copies[m_next];
        if ((fresh || m_newDevice) && !pixels.isEmpty()) {
            if (m_texture->pixelSize() != m_size) { m_texture->setPixelSize(m_size); m_texture->create(); }
            QRhiTextureSubresourceUploadDescription upload(pixels);
            upload.setDataStride(m_stride);
            u->uploadTexture(m_texture.get(), QRhiTextureUploadEntry(0, 0, upload));
        }
        m_newDevice = false;
        cb->beginPass(renderTarget(), m_ground, {1.0f, 0}, u);
        if (!pixels.isEmpty()) {
            const QSize out = renderTarget()->pixelSize();
            cb->setGraphicsPipeline(m_pipeline.get());
            cb->setViewport({0, 0, float(out.width()), float(out.height())});
            cb->setShaderResources();
            cb->draw(3);
        }
        cb->endPass();
    }

private:
    std::shared_ptr<Preview::Probe> m_probe;
    std::shared_ptr<Frames> m_frames;
    QColor m_ground;
    QByteArray m_copies[2];
    int m_next = 0;
    QSize m_size{1, 1};
    quint32 m_stride = 4;
    bool m_redraw = true, m_newDevice = true;
    QRhi *m_rhi = nullptr;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    std::unique_ptr<QRhiSampler> m_sampler;
    std::unique_ptr<QRhiTexture> m_texture;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
};

Preview::Preview(QQuickItem *parent) : QQuickRhiItem(parent)
{
    setSmooth(false);       // the renderer scales the picture. Qt only has to put it on the screen, pixel for pixel
    m_idle.setInterval(8);  // stopped, Qt draws nothing by itself: this notices the picture after a seek
    connect(&m_idle, &QTimer::timeout, this, &Preview::look);
    m_idle.start();
    connect(&Theme::get(), &Theme::changed, this, [this] { update(); });
}

QQuickRhiItemRenderer *Preview::createRenderer() { return new PreviewRenderer(probe); }

void Preview::itemChange(ItemChange change, const ItemChangeData &data)
{
    if (change == ItemSceneChange) {
        disconnect(m_frameLoop);
        if (data.window) m_frameLoop = connect(data.window, &QQuickWindow::afterAnimating, this, [this] { place(); if (m_project->playing()) update(); });
    }
    QQuickRhiItem::itemChange(change, data);
}

// Before every frame, because at 150% the parent can start between two screen pixels, and moves with the layout.
void Preview::place()
{
    const double dpr = window()->effectiveDevicePixelRatio();
    const QRectF area = parentItem()->mapRectToScene(parentItem()->boundingRect());
    const double left = std::ceil(area.left() * dpr - 0.01), top = std::ceil(area.top() * dpr - 0.01);
    const double w = std::floor(area.right() * dpr + 0.01) - left, h = std::floor(area.bottom() * dpr + 0.01) - top;
    // shortcut: 16:9, as the engine's preview always is today. Take it from the picture when projects can differ.
    const double width = std::max(16.0, std::floor(std::min(w, h * 16 / 9))), height = std::max(9.0, std::floor(std::min(h, w * 9 / 16)));
    const QPointF at((left + std::floor((w - width) / 2)) / dpr, (top + std::floor((h - height) / 2)) / dpr);
    setPosition(at - area.topLeft());
    setSize({width / dpr, height / dpr});
}

void Preview::look()
{
    const auto pictures = frames();
    if (m_project->playing() || (pictures && pictures->newest() != pictures->drawn)) update();
}
