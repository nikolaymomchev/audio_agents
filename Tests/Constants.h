#pragma once

/*
    The two numbers every suite declared for itself. No JUCE here, so the
    biquad suite, which links none, can include it too.
*/
namespace aa::tests
{
    constexpr double pi         = 3.14159265358979323846;
    constexpr double sampleRate = 48000.0;
}
