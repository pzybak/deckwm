#include "config.h"
#include "fx.h"
#include "status.h"
#include "test.h"
#include "theme.h"

#include <math.h>
#include <stdlib.h>

static struct battery bat(int pct, int state)
{
    struct battery b = { .present = true, .percent = pct };
    b.state = state;
    return b;
}

TEST(battery_rule)
{
    struct fx_policy p;
    fx_policy_init(&p, true);
    struct battery b = bat(50, BAT_DISCHARGING);
    CHECK(!fx_policy_battery(&p, &b, 20));
    CHECK(p.user);
    /* Crossing the threshold switches effects off once. */
    b.percent = 20;
    CHECK(fx_policy_battery(&p, &b, 20));
    CHECK(!p.user && p.auto_off && p.low);
    b.percent = 19;
    CHECK(!fx_policy_battery(&p, &b, 20));
    /* Plugging in brings them back. */
    b.state = BAT_CHARGING;
    CHECK(fx_policy_battery(&p, &b, 20));
    CHECK(p.user && !p.auto_off && !p.low);

    /* The user turns them back on while low: they stay on. */
    b.state = BAT_DISCHARGING;
    CHECK(fx_policy_battery(&p, &b, 20));
    fx_policy_set(&p, true);
    CHECK(p.user && !p.auto_off);
    CHECK(!fx_policy_battery(&p, &b, 20));
    CHECK(p.user);
    /* ... and recovering doesn't change anything either. */
    b.state = BAT_CHARGING;
    CHECK(!fx_policy_battery(&p, &b, 20));
    CHECK(p.user);

    /* Off by choice: a recovering battery doesn't turn them on. */
    fx_policy_init(&p, false);
    b.state = BAT_DISCHARGING;
    b.percent = 5;
    CHECK(!fx_policy_battery(&p, &b, 20));
    b.state = BAT_CHARGING;
    CHECK(!fx_policy_battery(&p, &b, 20));
    CHECK(!p.user);

    /* Threshold 0 and desktops: never. */
    fx_policy_init(&p, true);
    b.state = BAT_DISCHARGING;
    b.percent = 1;
    CHECK(!fx_policy_battery(&p, &b, 0));
    struct battery none = { 0 };
    CHECK(!fx_policy_battery(&p, &none, 20));
    CHECK(!fx_policy_battery(&p, NULL, 20));
    CHECK(p.user);
}

TEST(params)
{
    char *errs[4];
    size_t nerr = 0;
    struct theme *t = theme_parse("effect scanlines 1\neffect glow 2\neffect vignette 0\n", "t",
                                  errs, 4, &nerr);
    CHECK(t && nerr == 0);
    struct fx_params p = fx_params_for(t, 1);
    CHECK(fabs(p.scan_dark - 0.30) < 1e-6);
    CHECK_EQ_INT(p.scan_period, 3);
    CHECK(fabs(p.glow - 0.70) < 1e-6);
    CHECK(p.vignette == 0);
    CHECK(fx_params_any(&p));
    /* Spacing follows the UI scale, never under 2 px. */
    CHECK_EQ_INT(fx_params_for(t, 1.75).scan_period, 5);
    CHECK_EQ_INT(fx_params_for(t, 0.5).scan_period, 2);
    /* Strengths are capped so nothing goes black. */
    t->scanlines = 10;
    t->vignette = 10;
    p = fx_params_for(t, 1);
    CHECK(p.scan_dark <= 0.9f && p.vignette <= 0.9f);
    t->scanlines = t->glow = t->vignette = 0;
    p = fx_params_for(t, 1);
    CHECK(!fx_params_any(&p));
    p = fx_params_for(NULL, 1);
    CHECK(!fx_params_any(&p));
    theme_free(t);
}

TEST(ease_and_slide)
{
    CHECK(fx_ease(-1) == 0 && fx_ease(0) == 0 && fx_ease(1) == 1 && fx_ease(2) == 1);
    CHECK(fx_ease(0.5) > 0.5); /* ease-out: most of the way early */
    CHECK(fx_ease(0.25) < fx_ease(0.5));
    int ox, oy, nx, ny;
    /* Going right: the old view leaves left, the new comes from the right,
     * and they touch. */
    fx_slide_offsets(1, 0, 1000, 600, 0, &ox, &oy, &nx, &ny);
    CHECK(ox == 0 && oy == 0 && nx == 1000 && ny == 0);
    fx_slide_offsets(1, 0, 1000, 600, 0.25, &ox, &oy, &nx, &ny);
    CHECK_EQ_INT(ox, -250);
    CHECK_EQ_INT(nx, 750);
    fx_slide_offsets(1, 0, 1000, 600, 1, &ox, &oy, &nx, &ny);
    CHECK(ox == -1000 && nx == 0);
    /* Going up: the new node comes from above. */
    fx_slide_offsets(0, -1, 1000, 600, 0.5, &ox, &oy, &nx, &ny);
    CHECK(ox == 0 && oy == 300 && ny == -300);
}

TEST(config_directives)
{
    struct config *c = config_load_string("", "t");
    CHECK(c->effects);
    CHECK_EQ_INT(c->effects_battery, 20);
    CHECK_EQ_INT(c->animation_ms, 150);
    config_free(c);
    c = config_load_string("effects no\neffects_battery 0\nanimation_ms 0\n", "t");
    CHECK(!c->effects);
    CHECK_EQ_INT(c->effects_battery, 0);
    CHECK_EQ_INT(c->animation_ms, 0);
    CHECK_EQ_INT(c->nerrors, 0);
    config_free(c);
    c = config_load_string("effects maybe\neffects_battery 101\nanimation_ms -1\n"
                           "animation_ms 5s\n", "t");
    CHECK_EQ_INT(c->nerrors, 4);
    CHECK(c->effects);
    CHECK_EQ_INT(c->animation_ms, 150);
    config_free(c);
}

int main(void)
{
    RUN(battery_rule);
    RUN(params);
    RUN(ease_and_slide);
    RUN(config_directives);
    return test_summary();
}
