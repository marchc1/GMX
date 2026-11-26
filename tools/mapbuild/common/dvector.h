// Double precision 3D vector for tool geometry. Same shape and free function names as the SDK's Vector.
// Converting to and from Vector is always explicit: DVector( v ), Vector( d ), ToDVector( v ), ToVector( d ).
#pragma once

#include <cfloat>
#include <cmath>
#include "mathlib/vector.h"
#include "bspfile.h"

class DVector
{
public:
	double x, y, z;

	DVector() = default;
	constexpr DVector( double X, double Y, double Z ) : x( X ), y( Y ), z( Z ) {}
	explicit DVector( const Vector &v ) : x( v.x ), y( v.y ), z( v.z ) {}

	// narrows to float
	explicit operator Vector() const { return Vector( (vec_t)x, (vec_t)y, (vec_t)z ); }

	void Init( double X = 0.0, double Y = 0.0, double Z = 0.0 ) { x = X; y = Y; z = Z; }
	void Zero() { x = y = z = 0.0; }
	bool IsValid() const { return std::isfinite( x ) && std::isfinite( y ) && std::isfinite( z ); }

	double operator[]( int i ) const { return ( &x )[i]; }
	double &operator[]( int i ) { return ( &x )[i]; }
	double *Base() { return &x; }
	const double *Base() const { return &x; }

	bool operator==( const DVector &v ) const { return x == v.x && y == v.y && z == v.z; }
	bool operator!=( const DVector &v ) const { return !( *this == v ); }

	DVector &operator+=( const DVector &v ) { x += v.x; y += v.y; z += v.z; return *this; }
	DVector &operator-=( const DVector &v ) { x -= v.x; y -= v.y; z -= v.z; return *this; }
	DVector &operator*=( const DVector &v ) { x *= v.x; y *= v.y; z *= v.z; return *this; }
	DVector &operator/=( const DVector &v ) { x /= v.x; y /= v.y; z /= v.z; return *this; }
	DVector &operator*=( double s ) { x *= s; y *= s; z *= s; return *this; }
	DVector &operator/=( double s ) { double inv = 1.0 / s; x *= inv; y *= inv; z *= inv; return *this; }
	DVector &operator+=( double s ) { x += s; y += s; z += s; return *this; }
	DVector &operator-=( double s ) { x -= s; y -= s; z -= s; return *this; }

	DVector operator-() const { return DVector( -x, -y, -z ); }
	DVector operator+( const DVector &v ) const { return DVector( x + v.x, y + v.y, z + v.z ); }
	DVector operator-( const DVector &v ) const { return DVector( x - v.x, y - v.y, z - v.z ); }
	DVector operator*( const DVector &v ) const { return DVector( x * v.x, y * v.y, z * v.z ); }
	DVector operator/( const DVector &v ) const { return DVector( x / v.x, y / v.y, z / v.z ); }
	DVector operator*( double s ) const { return DVector( x * s, y * s, z * s ); }
	DVector operator/( double s ) const { double inv = 1.0 / s; return DVector( x * inv, y * inv, z * inv ); }

	double Dot( const DVector &v ) const { return x * v.x + y * v.y + z * v.z; }
	DVector Cross( const DVector &v ) const { return DVector( y * v.z - z * v.y, z * v.x - x * v.z, x * v.y - y * v.x ); }
	double LengthSqr() const { return x * x + y * y + z * z; }
	double Length() const { return std::sqrt( LengthSqr() ); }
	double DistToSqr( const DVector &v ) const { return ( *this - v ).LengthSqr(); }
	double DistTo( const DVector &v ) const { return ( *this - v ).Length(); }
	bool IsZero( double tolerance = 0.01 ) const
	{
		return x > -tolerance && x < tolerance && y > -tolerance && y < tolerance && z > -tolerance && z < tolerance;
	}
	void Negate() { x = -x; y = -y; z = -z; }

	// returns the old length, like VectorNormalize
	double NormalizeInPlace()
	{
		double len = Length();
		double inv = 1.0 / ( len + DBL_EPSILON );
		x *= inv; y *= inv; z *= inv;
		return len;
	}
	DVector Normalized() const { DVector v = *this; v.NormalizeInPlace(); return v; }
	DVector Min( const DVector &v ) const { return DVector( x < v.x ? x : v.x, y < v.y ? y : v.y, z < v.z ? z : v.z ); }
	DVector Max( const DVector &v ) const { return DVector( x > v.x ? x : v.x, y > v.y ? y : v.y, z > v.z ? z : v.z ); }
};

inline DVector operator*( double s, const DVector &v ) { return v * s; }

inline DVector ToDVector( const Vector &v ) { return DVector( v ); }
inline Vector ToVector( const DVector &v ) { return Vector( v ); }

// SDK style free functions

inline void VectorClear( DVector &a ) { a.x = a.y = a.z = 0.0; }
inline void VectorFill( DVector &a, double b ) { a.x = a.y = a.z = b; }
inline void VectorCopy( const DVector &src, DVector &dst ) { dst = src; }
inline void VectorNegate( DVector &a ) { a.Negate(); }
inline void VectorAdd( const DVector &a, const DVector &b, DVector &c ) { c = a + b; }
inline void VectorSubtract( const DVector &a, const DVector &b, DVector &c ) { c = a - b; }
inline void VectorMultiply( const DVector &a, double b, DVector &c ) { c = a * b; }
inline void VectorMultiply( const DVector &a, const DVector &b, DVector &c ) { c = a * b; }
inline void VectorScale( const DVector &in, double scale, DVector &out ) { out = in * scale; }
inline void VectorDivide( const DVector &a, double b, DVector &c ) { c = a / b; }
inline void VectorDivide( const DVector &a, const DVector &b, DVector &c ) { c = a / b; }
inline void VectorMA( const DVector &start, double scale, const DVector &direction, DVector &dest )
{
	dest.x = start.x + scale * direction.x;
	dest.y = start.y + scale * direction.y;
	dest.z = start.z + scale * direction.z;
}
inline void VectorLerp( const DVector &a, const DVector &b, double t, DVector &dest ) { dest = a + ( b - a ) * t; }
inline DVector VectorLerp( const DVector &a, const DVector &b, double t ) { return a + ( b - a ) * t; }
inline void VectorAbs( const DVector &a, DVector &b ) { b.Init( std::fabs( a.x ), std::fabs( a.y ), std::fabs( a.z ) ); }
inline void VectorMin( const DVector &a, const DVector &b, DVector &result ) { result = a.Min( b ); }
inline void VectorMax( const DVector &a, const DVector &b, DVector &result ) { result = a.Max( b ); }

inline double DotProduct( const DVector &a, const DVector &b ) { return a.Dot( b ); }
inline double DotProductAbs( const DVector &a, const DVector &b ) { return std::fabs( a.x * b.x ) + std::fabs( a.y * b.y ) + std::fabs( a.z * b.z ); }
inline void CrossProduct( const DVector &a, const DVector &b, DVector &result ) { result = a.Cross( b ); }
inline DVector CrossProduct( const DVector &a, const DVector &b ) { return a.Cross( b ); }

inline double VectorLength( const DVector &v ) { return v.Length(); }
inline double VectorNormalize( DVector &v ) { return v.NormalizeInPlace(); }
inline bool VectorsAreEqual( const DVector &a, const DVector &b, double tolerance = 0.0 )
{
	return std::fabs( a.x - b.x ) <= tolerance && std::fabs( a.y - b.y ) <= tolerance && std::fabs( a.z - b.z ) <= tolerance;
}
inline double VectorDistance( const DVector &a, const DVector &b ) { return a.DistTo( b ); }

// The SDK uses +-99999, too small past the stock world
inline void ClearBounds( DVector &mins, DVector &maxs )
{
	mins.Init( 1e30, 1e30, 1e30 );
	maxs.Init( -1e30, -1e30, -1e30 );
}

inline void AddPointToBounds( const DVector &v, DVector &mins, DVector &maxs )
{
	for ( int i = 0; i < 3; i++ )
	{
		if ( v[i] < mins[i] )
			mins[i] = v[i];
		if ( v[i] > maxs[i] )
			maxs[i] = v[i];
	}
}

// Double plane for tool geometry. dplane_t on disk stays float
struct DPlane
{
	DVector normal;
	double dist;
	int type;

	DPlane() = default;
	DPlane( const DVector &n, double d, int t = 0 ) : normal( n ), dist( d ), type( t ) {}
	explicit DPlane( const dplane_t &p ) : normal( p.normal ), dist( p.dist ), type( p.type ) {}

	// positive in front
	double DistTo( const DVector &point ) const { return normal.Dot( point ) - dist; }

	// narrows to float
	dplane_t ToDPlaneT() const
	{
		dplane_t p;
		p.normal = ToVector( normal );
		p.dist = (vec_t)dist;
		p.type = type;
		return p;
	}
};
