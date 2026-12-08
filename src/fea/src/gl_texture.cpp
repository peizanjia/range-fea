#include <QImage>

#include <rbl_logger.h>

#include "gl_texture.h"

thread_local GLTexture::FrameCache *GLTexture::FrameCache::active = nullptr;

GLTexture::FrameCache::FrameCache() : previous(active)
{
    active = this;
}

GLTexture::FrameCache::~FrameCache()
{
    active = this->previous;
}

GLTexture::GLTexture() = default;

GLTexture::~GLTexture()
{
    this->unload();
}

void GLTexture::load(const QString &file)
{
    this->unload();
    auto *cache = FrameCache::active;
    if (cache && cache->palettes.contains(file))
    {
        this->texture = cache->palettes.value(file).get();
    }
    else
    {
        QImage image(file);
        if (image.isNull())
        {
            RLogger::warning("Failed to load texture file '%s'\n", file.toUtf8().constData());
        }
        else
        {
            this->texture = new QOpenGLTexture(QOpenGLTexture::Target1D);
            this->texture->setData(image.flipped());
            this->texture->setMinMagFilters(QOpenGLTexture::LinearMipMapNearest, QOpenGLTexture::Linear);
            this->texture->setWrapMode(QOpenGLTexture::Repeat);
        }
        if (cache) cache->palettes.insert(file, std::shared_ptr<QOpenGLTexture>(this->texture));
        else this->ownsTexture = this->texture != nullptr;
    }
    if (this->texture) this->texture->bind();
}

void GLTexture::unload()
{
    if (this->texture) this->texture->release();
    if (this->ownsTexture) delete this->texture;
    this->texture = nullptr;
    this->ownsTexture = false;
}
