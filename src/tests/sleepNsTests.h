// SPDX-License-Identifier: GPL-3.0-or-later
/* OUTPUT

4 x busy_wait_us_32(0) 125 ticks .: 271 ns
3 x busy_wait_us_32(0) 94 ticks .: 203 ns
2 x busy_wait_us_32(0) 63 ticks .: 136 ns
1 x busy_wait_us_32(0) 32 ticks .: 69 ns

sleep_cycles(50) 52 ticks .: 112 ns
sleep_cycles(100) 104 ticks .: 225 ns
sleep_cycles(1000) 1004 ticks .: 2178 ns

sleep_ns(18) 12 ticks .: 26 ns
sleep_ns(32) 16 ticks .: 34 ns
sleep_ns(69) 32 ticks .: 69 ns
sleep_ns(100) 48 ticks .: 104 ns
sleep_ns(136) 64 ticks .: 138 ns
sleep_ns(203) 96 ticks .: 208 ns
sleep_ns(271) 128 ticks .: 277 ns
sleep_ns(500) 232 ticks .: 503 ns*/

    // Use this when timing is required like tests below.
    initSysTick((1 << 24) - 1);

    #define START s = getSysTick();
    #define END   e = getSysTick();
    #define NANOS (int)((float)(s - e) * tickNS)
    #define LOGTIME(method) LOG("%s %d ticks .: %d ns\n", method, s - e, (int)((float)(s - e) * tickNS));

    uint32_t s, e;

    START
    busy_wait_us_32(0);
    busy_wait_us_32(0);
    busy_wait_us_32(0);
    busy_wait_us_32(0);
    END
    LOGTIME("4 x busy_wait_us_32(0)")

    START
    busy_wait_us_32(0);
    busy_wait_us_32(0);
    busy_wait_us_32(0);
    END
    LOGTIME("3 x busy_wait_us_32(0)")

    START
    busy_wait_us_32(0);
    busy_wait_us_32(0);
    END
    LOGTIME("2 x busy_wait_us_32(0)")

    START
    busy_wait_us_32(0);
    END
    LOGTIME("1 x busy_wait_us_32(0)")

    START
    sleep_cycles(68);
    END
    LOGTIME("sleep_cycles(68)");

    START
    sleep_cycles(50);
    END
    LOGTIME("sleep_cycles(50)")

    START
    sleep_cycles(100);
    END
    LOGTIME("sleep_cycles(100)");

    START
    sleep_cycles(1000);
    END
    LOGTIME("sleep_cycles(1000)");


    START
    sleep_ns(18);
    END
    LOGTIME("sleep_ns(18)");

    START
    sleep_ns(32);
    END
    LOGTIME("sleep_ns(32)");

    START
    sleep_ns(69);
    END
    LOGTIME("sleep_ns(69)");

    START
    sleep_ns(100);
    END
    LOGTIME("sleep_ns(100)");

    START
    sleep_ns(136);
    END
    LOGTIME("sleep_ns(136)");

    START
    sleep_ns(200);
    END
    LOGTIME("sleep_ns(200)");

    START
    sleep_ns(203);
    END
    LOGTIME("sleep_ns(203)");

    START
    sleep_ns(271);
    END
    LOGTIME("sleep_ns(271)");

    START
    sleep_ns(500);
    END
    LOGTIME("sleep_ns(500)");

    while(true);
