// SPDX-License-Identifier: GPL-3.0-or-later
// VelocityFlatten stores a quarter-pixel length and a normalized angle.
// A zero vector has no meaningful direction. Test the raw range before
// converting so FSR3 can count damaged input instead of accepting silence.
bool pbz_valid(vec2 encoded)
{
    return encoded.x >= 0.0 && encoded.x < 300.0 &&
           (encoded.x == 0.0 || (encoded.y >= 0.0 && encoded.y <= 1.0));
}

vec2 pbz_motion(vec2 encoded)
{
    if (!pbz_valid(encoded) || encoded.x == 0.0)
        return vec2(0.0);
    float angle = (encoded.y - 0.5) * 6.28318530718;
    return vec2(-cos(angle), -sin(angle)) * (encoded.x * 4.0);
}
