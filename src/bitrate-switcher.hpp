#pragma once

struct BitrateSwitcher {
    int pending = -1;
    int applied = -1;
    int samples = 0;

    constexpr void interrupt()
    {
        pending = -1;
        samples = 0;
    }

    constexpr bool observe(int band, int stableSamples)
    {
        if (pending != band) {
            pending = band;
            samples = 0;
        }
        return applied != band && ++samples == stableSamples;
    }
};
