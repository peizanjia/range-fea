#ifndef PLANAR_ANNOTATIONS_H
#define PLANAR_ANNOTATIONS_H

class QPainter;
class QTransform;
class RModel;

namespace PlanarAnnotations
{
//! Paint schematic physical assignments over an XY view. worldToScreen maps
//! model XY to logical screen pixels; symbols keep a constant screen size.
//! Values are the first stored time sample. Hidden groups are omitted.
void paint(QPainter &painter, const RModel &model, const QTransform &worldToScreen, bool includeHidden = false);
}

#endif
