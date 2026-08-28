#pragma once

/*
    The check harness every suite shares.

    Five test files had their own byte-identical copy of this, counters and
    closing tally included, which meant five places to edit to change how a
    failure prints and five chances for one of them to drift. Nothing here uses
    JUCE, so BiquadTests - which links no JUCE modules at all - can include it on
    the same terms as the rest.
*/

#include <cmath>
#include <cstdio>
#include <string>

namespace aa::tests
{

inline int checksRun    = 0;
inline int checksFailed = 0;

inline void check (bool condition, const std::string& what)
{
    ++checksRun;

    if (! condition)
    {
        ++checksFailed;
        std::printf ("  FAIL  %s\n", what.c_str());
    }
}

inline void checkEqual (int actual, int expected, const std::string& what)
{
    ++checksRun;

    if (actual != expected)
    {
        ++checksFailed;
        std::printf ("  FAIL  %s: expected %d, got %d\n", what.c_str(), expected, actual);
    }
}

inline void checkClose (double actual, double expected, double tolerance, const std::string& what)
{
    ++checksRun;

    if (std::abs (actual - expected) > tolerance)
    {
        ++checksFailed;
        std::printf ("  FAIL  %s: expected %.4f, got %.4f (delta %.4f, tol %.4f)\n",
                     what.c_str(), expected, actual, std::abs (actual - expected), tolerance);
    }
}

/** Prints the tally and returns what main() should. */
inline int reportChecks()
{
    std::printf ("\n%d checks, %d failed\n", checksRun, checksFailed);

    return checksFailed == 0 ? 0 : 1;
}

} // namespace aa::tests

using aa::tests::check;
using aa::tests::checkClose;
using aa::tests::checkEqual;
using aa::tests::reportChecks;
