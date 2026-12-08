#pragma once

// Apple dynamic wallpaper (HEIC, isSolar): pick a frame from the sun-altitude schedule.
// macOS does not switch by clock time; the same frame shows for less time in winter.
// NOAA solar position converts (time, lat, lon) to altitude, then we interpolate.
// Pure functions, no file or rendering, so it can be unit tested.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace solar_wallpaper {

struct SunPosition {
    double altitudeDeg = 0.0;   // degrees above horizon, zenith positive
    double azimuthDeg = 0.0;    // degrees from north, increasing eastward
};

struct Keyframe {
    double altitudeDeg = 0.0;
    double azimuthDeg = 0.0;
    int frameIndex = 0;
};

struct FrameBlend {
    int frameA = 0;
    int frameB = 0;
    float blend = 0.0f;   // 0 = fully frameA, 1 = fully frameB
    bool valid = false;
};

// Julian day from seconds since 1970-01-01 00:00:00 UTC.
inline double JulianDay(double unixSecondsUtc) {
    return unixSecondsUtc / 86400.0 + 2440587.5;
}

// NOAA solar position, low precision, about 0.01 degree, enough for frame picking.
// latDeg positive north, lonDeg positive east.
inline SunPosition SunPositionAt(double unixSecondsUtc, double latDeg, double lonDeg) {
    const double jd = JulianDay(unixSecondsUtc);
    const double n = jd - 2451545.0;

    double L = std::fmod(280.460 + 0.9856474 * n, 360.0);
    if (L < 0.0) L += 360.0;
    double g = std::fmod(357.528 + 0.9856003 * n, 360.0);
    if (g < 0.0) g += 360.0;
    const double gRad = g * 3.14159265358979323846 / 180.0;

    const double lambda = L + 1.915 * std::sin(gRad) + 0.020 * std::sin(2.0 * gRad);
    const double lambdaRad = lambda * 3.14159265358979323846 / 180.0;
    const double epsilon = 23.439 - 0.0000004 * n;
    const double epsRad = epsilon * 3.14159265358979323846 / 180.0;

    const double ra = std::atan2(std::cos(epsRad) * std::sin(lambdaRad), std::cos(lambdaRad));
    const double dec = std::asin(std::sin(epsRad) * std::sin(lambdaRad));

    // Greenwich mean sidereal time, plus longitude gives local sidereal time.
    double gmstDeg = std::fmod(280.46061837 + 360.98564736629 * n, 360.0);
    if (gmstDeg < 0.0) gmstDeg += 360.0;
    const double lstRad = (gmstDeg + lonDeg) * 3.14159265358979323846 / 180.0;

    double ha = lstRad - ra;
    const double latRad = latDeg * 3.14159265358979323846 / 180.0;

    const double sinAlt = std::sin(latRad) * std::sin(dec) + std::cos(latRad) * std::cos(dec) * std::cos(ha);
    const double alt = std::asin(std::clamp(sinAlt, -1.0, 1.0));

    const double cosAz = (std::sin(dec) - std::sin(alt) * std::sin(latRad)) /
                         (std::cos(alt) * std::cos(latRad));
    double az = std::acos(std::clamp(cosAz, -1.0, 1.0));
    if (std::sin(ha) > 0.0) az = 2.0 * 3.14159265358979323846 - az;

    SunPosition out;
    out.altitudeDeg = alt * 180.0 / 3.14159265358979323846;
    out.azimuthDeg = az * 180.0 / 3.14159265358979323846;
    return out;
}

// Pick a frame from the Apple sun schedule by altitude.
// The schedule is ordered through the day; azimuth separates morning from afternoon,
// since the same altitude occurs twice. Azimuth at or above 180 degrees is afternoon.
inline FrameBlend BlendForSun(const SunPosition& sun, const Keyframe* frames, size_t count) {
    FrameBlend out;
    if (!frames || count == 0) return out;
    if (count == 1) {
        out.frameA = out.frameB = frames[0].frameIndex;
        out.valid = true;
        return out;
    }

    const bool afternoon = sun.azimuthDeg >= 180.0;
    size_t nearest = 0;
    double nearestDist = 1.0e18;
    for (size_t i = 0; i < count; ++i) {
        const bool keyAfternoon = frames[i].azimuthDeg >= 180.0;
        if (keyAfternoon != afternoon) continue;
        const double delta = std::fabs(frames[i].altitudeDeg - sun.altitudeDeg);
        if (delta < nearestDist) {
            nearestDist = delta;
            nearest = i;
        }
    }

    // Neighbor keyframe: the higher-altitude side in the morning, the lower one in the
    // afternoon, so the blend always moves forward through the day.
    size_t neighbor = nearest;
    if (afternoon) {
        if (nearest + 1 < count && frames[nearest + 1].azimuthDeg >= 180.0) neighbor = nearest + 1;
        else if (nearest > 0) neighbor = nearest - 1;
    } else {
        if (nearest + 1 < count && frames[nearest + 1].azimuthDeg < 180.0) neighbor = nearest + 1;
        else if (nearest > 0 && frames[nearest - 1].azimuthDeg < 180.0) neighbor = nearest - 1;
    }

    const double span = frames[neighbor].altitudeDeg - frames[nearest].altitudeDeg;
    float weight = 0.0f;
    if (std::fabs(span) > 0.01) {
        weight = static_cast<float>((sun.altitudeDeg - frames[nearest].altitudeDeg) / span);
        weight = std::clamp(weight, 0.0f, 1.0f);
    }

    out.frameA = frames[nearest].frameIndex;
    out.frameB = frames[neighbor].frameIndex;
    out.blend = weight;
    out.valid = true;
    return out;
}

// Taiyuan: 37.87 N, 112.55 E.
inline constexpr double kTaiyuanLatDeg = 37.87;
inline constexpr double kTaiyuanLonDeg = 112.55;

}  // namespace solar_wallpaper
