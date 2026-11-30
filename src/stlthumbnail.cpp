/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT

    KIO thumbnail plugin: renders previews for STL and STEP 3D models in
    Dolphin, Plasma file dialogs and other KDE applications.
*/

#include "stepmesh.h"
#include "stlmesh.h"
#include "stlrenderer.h"

#include <KIO/ThumbnailCreator>
#include <KPluginFactory>

#include <QImage>
#include <QUrl>

namespace
{
bool isStepFile(const KIO::ThumbnailRequest &request, const QString &path)
{
    if (request.mimeType() == QLatin1String("model/step"))
        return true;
    const QString suffix = path.section(QLatin1Char('.'), -1).toLower();
    return suffix == QLatin1String("step") || suffix == QLatin1String("stp");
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
        if (isStepFile(request, url.toLocalFile())) {
            if (!appendStepMesh(url.toLocalFile(), mesh))
                return KIO::ThumbnailResult::fail();
        } else {
            mesh = StlMesh::fromFile(url.toLocalFile());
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
