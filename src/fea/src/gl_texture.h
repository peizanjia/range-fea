#ifndef GL_TEXTURE_H
#define GL_TEXTURE_H

#include <QOpenGLTexture>

#include <QString>
#include <QHash>
#include <memory>

class GLTexture
{
    private:
        QOpenGLTexture *texture = nullptr;
        bool ownsTexture = false;

    public:
        // Reuse the palette across all entity groups and passes of one frame.
        // The cache owns GL resources only while the drawing context is current.
        class FrameCache
        {
        public:
            FrameCache();
            ~FrameCache();
            FrameCache(const FrameCache &) = delete;
            FrameCache &operator=(const FrameCache &) = delete;

        private:
            friend class GLTexture;
            static thread_local FrameCache *active;
            FrameCache *previous;
            QHash<QString, std::shared_ptr<QOpenGLTexture>> palettes;
        };


        //! Constructor.
        GLTexture();

        //! Destructor.
        ~GLTexture();

        //! Load texture
        void load(const QString &file);

        //! Unload texture
        void unload();
};

#endif // GL_TEXTURE_H
