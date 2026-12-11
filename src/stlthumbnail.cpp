/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT

    KIO thumbnail plugin: renders previews for STL, STEP and OBJ 3D models in
    Dolphin, Plasma file dialogs and other KDE applications.
*/

#include "objmesh.h"
#include "stepmesh.h"
#include "stlmesh.h"
#include "stlrenderer.h"

#include <KIO/ThumbnailCreator>
#include <KPluginFactory>

#include <QImage>
#include <QUrl>

namespace
{
enum class MeshFormat { Stl, Step, Obj };

MeshFormat meshFormat(const KIO::ThumbnailRequest &request, const QString &path)
{
    const QString mimeType = request.mimeType();
    if (mimeType == QLatin1String("model/step"))
        return MeshFormat::Step;
    if (mimeType == QLatin1String("model/obj") || mimeType == QLatin1String("application/x-tgif"))
        return MeshFormat::Obj;

    // The suffix is a fallback for files whose MIME type is unknown, which
    // happens with files on a network share or a custom .xml mapping.
    const QString suffix = path.section(QLatin1Char('.'), -1).toLower();
    if (suffix == QLatin1String("step") || suffix == QLatin1String("stp"))
        return MeshFormat::Step;
    if (suffix == QLatin1String("obj"))
        return MeshFormat::Obj;
    return MeshFormat::Stl;
}
}

class StlThumbnailCreator : public KIO::ThumbnailCreator
{
    Q_OBJECT

public:
    using KIO::ThumbnailCreator::ThumbnailCreator;

    KIO::ThumbnailResult create(const KIO::ThumbnailRequest &request) override
    {
        const QUrl url = request.url();
        if (!url.isLocalFile())
            return KIO::ThumbnailResult::fail();

        QSize size = request.targetSize();
        if (!size.isValid() || size.isEmpty())
            size = QSize(256, 256);
        size = size.boundedTo(QSize(2048, 2048));

        StlMesh mesh;
        const QString path = url.toLocalFile();
        switch (meshFormat(request, path)) {
        case MeshFormat::Step:
            if (!appendStepMesh(path, mesh))
                return KIO::ThumbnailResult::fail();
            break;
        case MeshFormat::Obj:
            if (!appendObjMesh(path, mesh))
                return KIO::ThumbnailResult::fail();
            break;
        case MeshFormat::Stl:
            mesh = StlMesh::fromFile(path);
            break;
        }
        if (mesh.isEmpty())
            return KIO::ThumbnailResult::fail();

        QImage image = renderStlThumbnail(mesh, size);
        if (image.isNull())
            return KIO::ThumbnailResult::fail();

        image.setDevicePixelRatio(request.devicePixelRatio());
        return KIO::ThumbnailResult::pass(image);
    }
};

K_PLUGIN_CLASS_WITH_JSON(StlThumbnailCreator, "stlthumbnail.json")

#include "stlthumbnail.moc"
