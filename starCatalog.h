#pragma once

struct CatalogStar {
    float x, y, z, magnitude, colorIndex;
};

inline constexpr CatalogStar brightStars[] = {
#include "brightstarcatalog.inc"
};
