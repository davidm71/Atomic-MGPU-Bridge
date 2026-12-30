        // ---- LR259: from an independent review of LR258 (inside the loop over seeds) ----
        {   // 1. the push won, "sooner" had failed its own comparison: back means off, not "sooner"
            governor g; g.reset(0); game x; x.slow_sooner = 1.05; bool sooner_later = false, chosen = false;
            const run_out o = run(g, x, 500, s, [&](double t, game &y, bool &, bool &, double &) { if (t > 110) { y.sd_push = 2.0; if (g.level() == SOONER) sooner_later = true; } if (t > 100 && t < 110 && g.level() == PUSH) chosen = true; });
            CHECK(chosen); CHECK(o.lvl == OFF); CHECK(!sooner_later);
        }
        for (double every : { 4.0, 8.0 })
        {   // 2. hitches that come with the push: found, and gone afterwards
            governor g; g.reset(0); const run_out o = run(g, game{}, 500, s, [&](double t, game &y, bool &, bool &, double &) { if (t > 110) y.hitch_push = every; });
            CHECK(o.lvl == SOONER); CHECK(o.last == said::stepped_back); CHECK(g.why & W_HITCH);
        }
        {   // rarer but longer ones
            governor g; g.reset(0); const run_out o = run(g, game{}, 900, s, [&](double t, game &y, bool &, bool &, double &) { if (t > 110) { y.hitch_push = 9; y.hitch_ms = 450; } });
            CHECK(o.lvl == SOONER);
        }
        {   // the same hitches from the game itself: the choice stays, and it does not keep trying
            governor g; g.reset(0); int off_runs = 0, before = PUSH; double nx = 0;
            const run_out o = run(g, game{}, 900, s, [&](double t, game &, bool &, bool &, double &e) { if (t > 110) { if (t > nx) { e = 140; nx = t + 4; } if (g.level() == OFF && before != OFF) ++off_runs; before = g.level(); } });
            CHECK(o.lvl == PUSH); CHECK(o.last == said::trial_cleared); CHECK(off_runs >= 1 && off_runs <= 2);
        }
        {   // 3. the push gets expensive: back within about 40 s, without a trial
            governor g; g.reset(0); int at = -1; bool off_seen = false;
            const run_out o = run(g, game{}, 300, s, [&](double t, game &y, bool &, bool &, double &) { if (t > 110) { y.push_cost = 4.0; if (g.level() == OFF) off_seen = true; } if (t > 152 && at < 0) at = g.level(); });
            CHECK(at == SOONER); CHECK(o.lvl == SOONER); CHECK(!off_seen); CHECK(g.why == W_PUSH);
            governor h; h.reset(0); game x; x.slow_sooner = 1.05;
            CHECK(run(h, x, 300, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) y.push_cost = 4.0; }).lvl == OFF);
        }
        {   // a spike now and then is not that, and neither is a push that hovers just under the limit
            governor g; g.reset(0); CHECK(run(g, game{}, 600, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) y.push_cost = fmod(t, 60.0) < 15.0 ? 3.0 : 0.1; }).lvl == PUSH);
            governor h; h.reset(0); CHECK(run(h, game{}, 600, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) y.push_cost = 0.9; }).lvl == PUSH);
        }
        {   // the push makes the game slower later on / the whole scene is slower: only the first is its doing
            governor g; g.reset(0); CHECK(run(g, game{}, 500, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) y.slow_push = 1.2; }).lvl == SOONER);
            governor h; h.reset(0); CHECK(run(h, game{}, 500, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) y.fps = 36; }).lvl == PUSH);
        }
        {   // loading, menus, the panel or another window in front, a pause: never a reason, not even for a trial
            governor g; g.reset(0); bool left = false;
            const run_out o = run(g, game{}, 900, s, [&](double t, game &, bool &b, bool &v, double &e) {
                if (t < 110) return; if (g.level() != PUSH) left = true;
                const double k = fmod(t, 100.0);
                if (k < 9) e = 180;                                  // loading: one long row of stalls
                else if (k > 20 && k < 40) { v = false; e = int(t * 10) % 20 == 0 ? 140 : 0; }   // a menu that stutters
                else if (k > 50 && k < 70) { b = true; e = int(t * 10) % 20 == 0 ? 140 : 0; }    // Alt+Tab
                else if (k > 80 && k < 80.05) e = 4000; });          // paused
            CHECK(!left); CHECK(o.lvl == PUSH); CHECK(o.last == said::chosen);
        }
        {   // the push stalls the game twice a second, for good: not taken for loading for ever
            governor g; g.reset(0); const run_out o = run(g, game{}, 600, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) y.hitch_push = 0.35; });
            CHECK(o.lvl == SOONER);
        }
        {   // hitches between menus still add up
            governor g; g.reset(0); const run_out o = run(g, game{}, 900, s, [](double t, game &y, bool &, bool &v, double &) { if (t > 110) { y.hitch_push = 4; v = fmod(t, 30.0) > 11.0; } });
            CHECK(o.lvl == SOONER);
        }
        {   // LR261, from the review of LR260: a trial with a hitch in every window must not lose the evenness reference
            governor g; g.reset(0); game x; x.slow_sooner = 1.05; double nx = 0; int before = -1;
            const run_out o = run(g, x, 900, s, [&](double t, game &y, bool &, bool &, double &e) { if (t > 110) y.sd_push = 2.0; if (t > 110 && t < 220 && t > nx) { e = 140; nx = t + 4; } if (t < 220) before = g.level(); });
            CHECK(before == PUSH || before == OFF); CHECK(o.lvl == OFF); CHECK(g.base.shown_mean > 0);
        }
        {   // LR264: the game itself hitches every 3 s for good, whatever is on; the push also makes the shown frames less even
            for (int c = 0; c < 2; ++c)
            {
                use_calm = c != 0; governor g; g.reset(0); double nx = 0; unsigned why = 0;
                const run_out o = run(g, game{}, 900, s, [&](double t, game &y, bool &, bool &, double &e) { if (t > 110) { if (why == 0 && g.level() == SOONER) why = g.why; y.sd_push = 2.0; if (t > nx) { e = 140; nx = t + 3; } } });
                if (c == 0) CHECK(o.lvl == PUSH); else { CHECK(o.lvl == SOONER); CHECK(why & W_UNEVEN); }   // LR263 never noticed
            }
            // the same hitches with nothing less even, and with frames less even whatever is on: not its doing
            governor h; h.reset(0); double nx = 0; CHECK(run(h, game{}, 900, s, [&](double t, game &, bool &, bool &, double &e) { if (t > 110 && t > nx) { e = 140; nx = t + 3; } }).lvl == PUSH);
            governor k; k.reset(0); nx = 0; CHECK(run(k, game{}, 900, s, [&](double t, game &y, bool &, bool &, double &e) { if (t > 110) { y.sd = 2.6; if (t > nx) { e = 140; nx = t + 3; } } }).lvl == PUSH);
        }
        {   // set by hand: watched by nobody
            governor g; g.reset(2); CHECK(run(g, game{}, 400, s, [](double t, game &y, bool &, bool &, double &) { if (t > 60) { y.hitch_push = 4; y.push_cost = 4; y.sd_push = 2; } }).lvl == PUSH);
        }
