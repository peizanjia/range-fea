#ifndef RPLANAR_TRIANGLE_GEOMETRY_H
#define RPLANAR_TRIANGLE_GEOMETRY_H

#include <algorithm>
#include <array>
#include <cmath>

namespace RPlanarTriangleGeometry
{
//! Require one nondegenerate orientation over the complete quadratic triangle.
//! Nodes are corners 0,1,2 followed by edge midsides 01,12,20.
inline bool valid(const std::array<std::array<double,2>,6> &points)
{
    for (const auto &point:points)
        if (!std::isfinite(point[0]) || !std::isfinite(point[1])) return false;
    const auto det=[&](double u,double v) {
        const double w=1-u-v;
        const std::array<double,6> du{{1-4*w,4*u-1,0,4*(w-u),4*v,-4*v}};
        const std::array<double,6> dv{{1-4*w,0,4*v-1,-4*u,4*u,4*(w-v)}};
        std::array<double,4> j{{0,0,0,0}};
        for (unsigned k=0;k<6;++k)
        {
            const double x=points[k][0]-points[0][0],y=points[k][1]-points[0][1];
            j[0]+=du[k]*x; j[1]+=dv[k]*x; j[2]+=du[k]*y; j[3]+=dv[k]*y;
        }
        return j[0]*j[3]-j[1]*j[2];
    };
    // The determinant is quadratic: check its exact extrema on the closed
    // reference triangle, including stationary points on all three edges.
    const double orientation=det(1.0/3,1.0/3)>0 ? 1 : -1;
    const auto f=[&](double u,double v) { return orientation*det(u,v); };
    const double a=f(0,0),b=f(1,0),c=f(0,1),d=f(.5,0),e=f(0,.5),h=f(.5,.5);
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c)
        || !std::isfinite(d) || !std::isfinite(e) || !std::isfinite(h)) return false;
    const double A=2*(b+a-2*d),C=2*(c+a-2*e),D=b-a-A,E=c-a-C,B=4*(h-a-.25*A-.25*C-.5*D-.5*E);
    double minimum=std::min({a,b,c});
    const auto consider=[&](double u,double v) { if (u>=0 && v>=0 && u+v<=1) minimum=std::min(minimum,f(u,v)); };
    if (A!=0) consider(-D/(2*A),0);
    if (C!=0) consider(0,-E/(2*C));
    const double qa=A-B+C,qb=B-2*C+D-E;
    if (qa!=0) { const double u=-qb/(2*qa); consider(u,1-u); }
    const double determinant=4*A*C-B*B;
    if (determinant!=0) consider((B*E-2*C*D)/determinant,(B*D-2*A*E)/determinant);
    double scale=0;
    for (unsigned k=1;k<6;++k)
        scale=std::max(scale,std::hypot(points[k][0]-points[0][0],points[k][1]-points[0][1]));
    return std::isfinite(minimum) && minimum>1e-14*scale*scale;
}
}

#endif
