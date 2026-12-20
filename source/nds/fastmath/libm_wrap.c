/* fastmath wrap code */
#include "dsmath.h"

double __real_sqrt(double x);
float __real_powf(float x, float y);

double __wrap_cos(double x)
{
    return dsmCosF((float)x);
}

double __wrap_sqrt(double x)
{
    if (!(x > 1e-30 && x < 1e30)) return __real_sqrt(x);
    const double r = dsmSqrtF((float)x);
    return 0.5 * (r + x / r);
}

float __wrap_powf(float x, float y)
{
    if (y == 1.5f && x >= 0.0f) return x * dsmSqrtF(x);
    return __real_powf(x, y);
}
