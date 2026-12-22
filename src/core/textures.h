#pragma once
#include "mesh.h"

// Decodes the pictures a model's materials use, from the bytes the readers copied out of the file, and
// drops those that can't be read: their triangles go back to a flat colour. PNG and JPEG only, by the
// decoders that are part of Windows. Call it on any thread, once, before drawing. Never throws.
void DecodeTextures(Mesh& mesh);
