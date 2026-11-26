// GMod's vrad keeps polylib in float, and some lighting results depend on how those sums round.
// These reproduce GMod's float winding math on our double windings.
#pragma once

#include "mathlib/vector.h"
#include "polylib.h"

// vrad_dll 0x18006caa0
void GModWindingCenter( winding_t *w, Vector &center );
// vrad_dll 0x18006c680
float GModWindingArea( winding_t *w );
// vrad_dll 0x18006c790
float GModWindingAreaAndBalancePoint( winding_t *w, Vector &center );
// vrad_dll 0x18006b590
void GModClipWindingEpsilon( winding_t *in, const Vector &normal, float dist, float epsilon, winding_t **front, winding_t **back );
// vrad_dll 0x18007e0b0, mathlib's VectorNormalize
float GModVectorNormalize( Vector &v );
// vrad_dll 0x18006add0
winding_t *GModBaseWindingForPlane( const Vector &normal, float dist );
// vrad_dll 0x18006b1b0
void GModChopWindingInPlace( winding_t **inout, const Vector &normal, float dist, float epsilon );
