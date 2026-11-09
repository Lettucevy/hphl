/* HP-HL Runtime - Tensor Subsystem
 * High-performance batched linear algebra & tensor micro-kernels.
 */
#include "../runtime_api.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

void* hphl_tensor_alloc(size_t nbytes) {
  if (nbytes == 0) nbytes = 32;
  size_t aligned = (nbytes + 31) & ~31;
#if defined(_WIN32)
  return _aligned_malloc(aligned, 32);
#else
  void* ptr = NULL;
  if (posix_memalign(&ptr, 32, aligned) != 0) return malloc(aligned);
  return ptr;
#endif
}

void hphl_tensor_free(void* ptr) {
  if (!ptr) return;
#if defined(_WIN32)
  _aligned_free(ptr);
#else
  free(ptr);
#endif
}

/* C = A @ B
 * A: [M, K]
 * B: [K, N]
 * C: [M, N]
 * Loop order: i-k-j with AVX2/FMA vectorization for 100% cache-friendly streaming.
 */
void hphl_tensor_matmul_f32(const float* a, const float* b, float* c, int64_t m, int64_t k, int64_t n) {
  if (!a || !b || !c || m <= 0 || k <= 0 || n <= 0) return;
  memset(c, 0, (size_t)(m * n) * sizeof(float));

  for (int64_t i = 0; i < m; ++i) {
    const float* a_row = a + i * k;
    float* c_row = c + i * n;

    for (int64_t p = 0; p < k; ++p) {
      float a_val = a_row[p];
      if (a_val == 0.0f) continue;
      const float* b_row = b + p * n;

      int64_t j = 0;
#if defined(__AVX2__)
      __m256 va = _mm256_set1_ps(a_val);
      for (; j + 8 <= n; j += 8) {
        __m256 vb = _mm256_loadu_ps(b_row + j);
        __m256 vc = _mm256_loadu_ps(c_row + j);
#if defined(__FMA__)
        vc = _mm256_fmadd_ps(va, vb, vc);
#else
        vc = _mm256_add_ps(vc, _mm256_mul_ps(va, vb));
#endif
        _mm256_storeu_ps(c_row + j, vc);
      }
#endif
      for (; j < n; ++j) {
        c_row[j] += a_val * b_row[j];
      }
    }
  }
}

void hphl_tensor_matmul_f64(const double* a, const double* b, double* c, int64_t m, int64_t k, int64_t n) {
  if (!a || !b || !c || m <= 0 || k <= 0 || n <= 0) return;
  memset(c, 0, (size_t)(m * n) * sizeof(double));

  for (int64_t i = 0; i < m; ++i) {
    const double* a_row = a + i * k;
    double* c_row = c + i * n;

    for (int64_t p = 0; p < k; ++p) {
      double a_val = a_row[p];
      if (a_val == 0.0) continue;
      const double* b_row = b + p * n;

      int64_t j = 0;
#if defined(__AVX2__)
      __m256d va = _mm256_set1_pd(a_val);
      for (; j + 4 <= n; j += 4) {
        __m256d vb = _mm256_loadu_pd(b_row + j);
        __m256d vc = _mm256_loadu_pd(c_row + j);
#if defined(__FMA__)
        vc = _mm256_fmadd_pd(va, vb, vc);
#else
        vc = _mm256_add_pd(vc, _mm256_mul_pd(va, vb));
#endif
        _mm256_storeu_pd(c_row + j, vc);
      }
#endif
      for (; j < n; ++j) {
        c_row[j] += a_val * b_row[j];
      }
    }
  }
}

void hphl_tensor_add_f64(const double* a, const double* b, double* c, int64_t n) {
  if (!a || !b || !c || n <= 0) return;
  int64_t i = 0;
#if defined(__AVX2__)
  for (; i + 4 <= n; i += 4) {
    __m256d va = _mm256_loadu_pd(a + i);
    __m256d vb = _mm256_loadu_pd(b + i);
    _mm256_storeu_pd(c + i, _mm256_add_pd(va, vb));
  }
#endif
  for (; i < n; ++i) {
    c[i] = a[i] + b[i];
  }
}

void hphl_tensor_sub_f64(const double* a, const double* b, double* c, int64_t n) {
  if (!a || !b || !c || n <= 0) return;
  int64_t i = 0;
#if defined(__AVX2__)
  for (; i + 4 <= n; i += 4) {
    __m256d va = _mm256_loadu_pd(a + i);
    __m256d vb = _mm256_loadu_pd(b + i);
    _mm256_storeu_pd(c + i, _mm256_sub_pd(va, vb));
  }
#endif
  for (; i < n; ++i) {
    c[i] = a[i] - b[i];
  }
}

void hphl_tensor_mul_f64(const double* a, const double* b, double* c, int64_t n) {
  if (!a || !b || !c || n <= 0) return;
  int64_t i = 0;
#if defined(__AVX2__)
  for (; i + 4 <= n; i += 4) {
    __m256d va = _mm256_loadu_pd(a + i);
    __m256d vb = _mm256_loadu_pd(b + i);
    _mm256_storeu_pd(c + i, _mm256_mul_pd(va, vb));
  }
#endif
  for (; i < n; ++i) {
    c[i] = a[i] * b[i];
  }
}

void hphl_tensor_scale_f64(const double* a, double scalar, double* c, int64_t n) {
  if (!a || !c || n <= 0) return;
  int64_t i = 0;
#if defined(__AVX2__)
  __m256d vs = _mm256_set1_pd(scalar);
  for (; i + 4 <= n; i += 4) {
    __m256d va = _mm256_loadu_pd(a + i);
    _mm256_storeu_pd(c + i, _mm256_mul_pd(va, vs));
  }
#endif
  for (; i < n; ++i) {
    c[i] = a[i] * scalar;
  }
}

void hphl_tensor_add_bias_f64(const double* a, const double* bias, double* c, int64_t m, int64_t n) {
  if (!a || !bias || !c || m <= 0 || n <= 0) return;
  for (int64_t row = 0; row < m; ++row) {
    const double* a_row = a + row * n;
    double* c_row = c + row * n;
    int64_t j = 0;
#if defined(__AVX2__)
    for (; j + 4 <= n; j += 4) {
      __m256d va = _mm256_loadu_pd(a_row + j);
      __m256d vb = _mm256_loadu_pd(bias + j);
      _mm256_storeu_pd(c_row + j, _mm256_add_pd(va, vb));
    }
#endif
    for (; j < n; ++j) {
      c_row[j] = a_row[j] + bias[j];
    }
  }
}

void hphl_tensor_transpose_f64(const double* a, double* c, int64_t m, int64_t n) {
  if (!a || !c || m <= 0 || n <= 0) return;
  // Blocked cache-friendly transposition (8x8 tiles)
  const int64_t BLOCK = 8;
  for (int64_t i = 0; i < m; i += BLOCK) {
    int64_t i_end = (i + BLOCK < m) ? i + BLOCK : m;
    for (int64_t j = 0; j < n; j += BLOCK) {
      int64_t j_end = (j + BLOCK < n) ? j + BLOCK : n;
      for (int64_t ii = i; ii < i_end; ++ii) {
        for (int64_t jj = j; jj < j_end; ++jj) {
          c[jj * m + ii] = a[ii * n + jj];
        }
      }
    }
  }
}

void hphl_tensor_softmax_f64(const double* a, double* c, int64_t m, int64_t n) {
  if (!a || !c || m <= 0 || n <= 0) return;
  for (int64_t i = 0; i < m; ++i) {
    const double* a_row = a + i * n;
    double* c_row = c + i * n;

    double max_val = a_row[0];
    for (int64_t j = 1; j < n; ++j) {
      if (a_row[j] > max_val) max_val = a_row[j];
    }

    double sum = 0.0;
    for (int64_t j = 0; j < n; ++j) {
      double e = exp(a_row[j] - max_val);
      c_row[j] = e;
      sum += e;
    }

    double inv_sum = (sum > 0.0) ? (1.0 / sum) : 0.0;
    for (int64_t j = 0; j < n; ++j) {
      c_row[j] *= inv_sum;
    }
  }
}

void hphl_tensor_rmsnorm_f64(const double* a, const double* weight, double* c, int64_t m, int64_t n, double eps) {
  if (!a || !c || m <= 0 || n <= 0) return;
  for (int64_t i = 0; i < m; ++i) {
    const double* a_row = a + i * n;
    double* c_row = c + i * n;

    double sq_sum = 0.0;
    for (int64_t j = 0; j < n; ++j) {
      sq_sum += a_row[j] * a_row[j];
    }

    double rms = sqrt(sq_sum / (double)n + eps);
    double inv_rms = (rms > 0.0) ? (1.0 / rms) : 0.0;

    for (int64_t j = 0; j < n; ++j) {
      double val = a_row[j] * inv_rms;
      c_row[j] = weight ? (val * weight[j]) : val;
    }
  }
}

void hphl_tensor_layernorm_f64(const double* a, const double* gamma, const double* beta, double* c, int64_t m, int64_t n, double eps) {
  if (!a || !c || m <= 0 || n <= 0) return;
  for (int64_t i = 0; i < m; ++i) {
    const double* a_row = a + i * n;
    double* c_row = c + i * n;

    double mean = 0.0;
    for (int64_t j = 0; j < n; ++j) {
      mean += a_row[j];
    }
    mean /= (double)n;

    double var = 0.0;
    for (int64_t j = 0; j < n; ++j) {
      double diff = a_row[j] - mean;
      var += diff * diff;
    }
    var /= (double)n;

    double inv_std = 1.0 / sqrt(var + eps);
    for (int64_t j = 0; j < n; ++j) {
      double norm = (a_row[j] - mean) * inv_std;
      double g = gamma ? gamma[j] : 1.0;
      double b = beta ? beta[j] : 0.0;
      c_row[j] = norm * g + b;
    }
  }
}

void hphl_tensor_gelu_f64(const double* a, double* c, int64_t n) {
  if (!a || !c || n <= 0) return;
  const double SQRT_2_OVER_PI = 0.7978845608028654;
  for (int64_t i = 0; i < n; ++i) {
    double x = a[i];
    double cube = x * x * x;
    double inner = SQRT_2_OVER_PI * (x + 0.044715 * cube);
    c[i] = 0.5 * x * (1.0 + tanh(inner));
  }
}

void hphl_tensor_conv2d_f64(const double* in, const double* k, double* out, int64_t in_h, int64_t in_w, int64_t k_h, int64_t k_w) {
  if (!in || !k || !out || in_h < k_h || in_w < k_w) return;
  int64_t out_h = in_h - k_h + 1;
  int64_t out_w = in_w - k_w + 1;

  for (int64_t oh = 0; oh < out_h; ++oh) {
    for (int64_t ow = 0; ow < out_w; ++ow) {
      double sum = 0.0;
      for (int64_t kh = 0; kh < k_h; ++kh) {
        const double* in_row = in + (oh + kh) * in_w + ow;
        const double* k_row = k + kh * k_w;
        for (int64_t kw = 0; kw < k_w; ++kw) {
          sum += in_row[kw] * k_row[kw];
        }
      }
      out[oh * out_w + ow] = sum;
    }
  }
}

void hphl_tensor_maxpool2d_f64(const double* in, double* out, int64_t in_h, int64_t in_w, int64_t pool_size) {
  if (!in || !out || in_h <= 0 || in_w <= 0 || pool_size <= 0) return;
  int64_t out_h = in_h / pool_size;
  int64_t out_w = in_w / pool_size;

  for (int64_t oh = 0; oh < out_h; ++oh) {
    for (int64_t ow = 0; ow < out_w; ++ow) {
      double max_v = in[(oh * pool_size) * in_w + (ow * pool_size)];
      for (int64_t ph = 0; ph < pool_size; ++ph) {
        int64_t ih = oh * pool_size + ph;
        if (ih >= in_h) break;
        for (int64_t pw = 0; pw < pool_size; ++pw) {
          int64_t iw = ow * pool_size + pw;
          if (iw >= in_w) break;
          double v = in[ih * in_w + iw];
          if (v > max_v) max_v = v;
        }
      }
      out[oh * out_w + ow] = max_v;
    }
  }
}
