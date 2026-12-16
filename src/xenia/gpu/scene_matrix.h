/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_SCENE_MATRIX_H_
#define XENIA_GPU_SCENE_MATRIX_H_

#include <algorithm>
#include <cmath>

namespace xe {
namespace gpu {
namespace scene_matrix {

// Matrices in a title's constants, as 4 rows: coordinate i of the result is
// dot(row i, position). Those to clip space have all 4, those that place
// something in the world only the first 3.

inline double Dot(const double* a, const double* b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void Read4x4(const float* constants, bool columns, double* rows) {
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      rows[i * 4 + j] = columns ? constants[j * 4 + i] : constants[i * 4 + j];
    }
  }
}

inline void Read4x3(const float* constants, bool columns, double* rows) {
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 4; ++j) {
      rows[i * 4 + j] = columns ? constants[j * 4 + i] : constants[i * 4 + j];
    }
  }
}

// What a perspective projection does to the depth, from wherever it's seen: the
// third row is a * the fourth + (0, 0, 0, b). False if it isn't one.
inline bool GetDepth(const double* m, double& a, double& b) {
  const double w = Dot(m + 12, m + 12);
  if (!(w > 1.0e-6 && w < 1.0e6)) {
    return false;
  }
  a = Dot(m + 8, m + 12) / w;
  b = m[11] - a * m[15];
  double off = 0.0;
  for (int i = 0; i < 3; ++i) {
    off = std::max(off, std::abs(m[8 + i] - a * m[12 + i]));
  }
  return std::abs(a) < 4.0 && off < 2.0e-3 * std::sqrt(w) &&
         std::abs(b) > 1.0e-7;
}

// The near plane is where the depth is 1 if the depth is larger the nearer, and
// where it's 0 otherwise.
inline double GetNearPlane(double a, double b) {
  return b > 0.0 ? b / (1.0 - a) : -b / a;
}

inline bool IsPerspective(const double* m, double& a, double& b) {
  for (int i = 0; i < 16; ++i) {
    if (!std::isfinite(m[i]) || std::abs(m[i]) > 1.0e9) {
      return false;
    }
  }
  if (!GetDepth(m, a, b)) {
    return false;
  }
  const double w = Dot(m + 12, m + 12);
  const double x = Dot(m, m), y = Dot(m + 4, m + 4);
  return x > w * 0.01 && y > w * 0.01 && x < w * 1.0e5 && y < w * 1.0e5 &&
         std::abs(Dot(m, m + 4)) < 0.01 * std::sqrt(x * y) &&
         std::abs(Dot(m, m + 12)) < 0.05 * std::sqrt(x * w) &&
         std::abs(Dot(m + 4, m + 12)) < 0.05 * std::sqrt(y * w);
}

// Whether a 4x3 matrix only turns, moves and evenly scales.
inline bool IsPlacing(const double* m, double& scale) {
  double lengths[3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 4; ++j) {
      if (!std::isfinite(m[i * 4 + j]) || std::abs(m[i * 4 + j]) > 1.0e7) {
        return false;
      }
    }
    lengths[i] = std::sqrt(Dot(m + i * 4, m + i * 4));
    if (lengths[i] < 1.0e-3 || lengths[i] > 1.0e3) {
      return false;
    }
  }
  for (int i = 0; i < 3; ++i) {
    const int j = (i + 1) % 3;
    if (std::abs(lengths[i] - lengths[j]) > 0.01 * lengths[i] ||
        std::abs(Dot(m + i * 4, m + j * 4)) > 0.01 * lengths[i] * lengths[j]) {
      return false;
    }
  }
  scale = lengths[0];
  return true;
}

// a (4x4) * b (4x3).
inline void Multiply(const double* a, const double* b, double* out) {
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      double sum = j == 3 ? a[i * 4 + 3] : 0.0;
      for (int k = 0; k < 3; ++k) {
        sum += a[i * 4 + k] * b[k * 4 + j];
      }
      out[i * 4 + j] = sum;
    }
  }
}

// Of one IsPlacing is true for.
inline void InvertPlacing(const double* m, double scale, double* out) {
  const double by = 1.0 / (scale * scale);
  for (int i = 0; i < 3; ++i) {
    out[i * 4 + 3] = 0.0;
    for (int j = 0; j < 3; ++j) {
      out[i * 4 + j] = m[j * 4 + i] * by;
      out[i * 4 + 3] -= m[j * 4 + i] * by * m[j * 4 + 3];
    }
  }
}

// Whether a viewport is for a view of the whole picture. Shadows and
// reflections have another shape. A picture drawn narrower than it's shown has
// its height.
inline bool IsWholePicture(double width, double height, double picture_width,
                           double picture_height) {
  if (!(width > 0.0 && height > 0.0)) {
    return false;
  }
  const double shape = width * picture_height / (height * picture_width);
  return std::abs(shape - 1.0) <= 0.15 ||
         (std::abs(height / picture_height - 1.0) <= 0.06 && shape >= 0.5 &&
          shape < 1.0);
}

// Where a camera stands.
inline void EyeOf(const double* m, double* eye) {
  const double* rows[] = {m, m + 4, m + 12};
  double cross[3][3];
  for (int i = 0; i < 3; ++i) {
    const double* a = rows[(i + 1) % 3];
    const double* b = rows[(i + 2) % 3];
    for (int j = 0; j < 3; ++j) {
      cross[i][j] =
          a[(j + 1) % 3] * b[(j + 2) % 3] - a[(j + 2) % 3] * b[(j + 1) % 3];
    }
  }
  const double volume = Dot(rows[0], cross[0]);
  for (int j = 0; j < 3; ++j) {
    eye[j] = 0.0;
    for (int i = 0; i < 3 && volume; ++i) {
      eye[j] -= rows[i][3] * cross[i][j] / volume;
    }
  }
}

// Whether two matrices to clip space are the same camera, but for rounding.
inline bool Same(const double* a, const double* b) {
  // By row: they're in very different units.
  for (int i = 0; i < 4; ++i) {
    const double size = std::sqrt(Dot(a + i * 4, a + i * 4)) +
                        std::abs(a[i * 4 + 3]) * 0.01 + 1.0e-6;
    for (int j = 0; j < 3; ++j) {
      if (std::abs(a[i * 4 + j] - b[i * 4 + j]) > 2.0e-3 * size) {
        return false;
      }
    }
    if (std::abs(a[i * 4 + 3] - b[i * 4 + 3]) >
        2.0e-3 * size + std::abs(a[i * 4 + 3]) * 1.0e-3) {
      return false;
    }
  }
  return true;
}

}  // namespace scene_matrix
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_SCENE_MATRIX_H_
