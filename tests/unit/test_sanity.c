#include "test.h"

TEST(framework_counts_checks)
{
    CHECK(1 + 1 == 2);
    CHECK_EQ_INT(6 * 7, 42);
    CHECK_EQ_STR("deck", "deck");
}

int main(void)
{
    RUN(framework_counts_checks);
    return test_summary();
}
