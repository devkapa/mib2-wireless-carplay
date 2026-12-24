/* wcar: freestanding shim for the vendored libopus - ARM cross build only. The FIXED_POINT decoder needs no libm (the
 * unit's libm is not linked); declarations only, so any real use shows up as an unresolved symbol at link time. */
#ifndef WCAR_OPUS_MATH_H
#define WCAR_OPUS_MATH_H
double floor(double); double sqrt(double); double exp(double); double log(double); double pow(double, double);
double fabs(double); double cos(double); double sin(double); double atan(double); double atan2(double, double);
float floorf(float); float sqrtf(float); float expf(float); float logf(float); float fabsf(float);
#endif
