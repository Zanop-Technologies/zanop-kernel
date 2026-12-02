#include "../../src/apps/calculator_eval.hpp"
#include <cassert>
#include <cstdio>

int main() {
    struct Case { const char* expr; bool ok; int value; };
    Case cases[] = {{"12+5",true,17},{"2-8",true,-6},{"5*6",true,30},{"7/2",true,3},{"0/1",true,0},{"2147483647+0",true,2147483647},{"0-2147483647",true,-2147483647},{"2147483647+1",false,0},{"2147483647*2147483647",false,0},{"2147483648+0",false,0},{"99999999999999999999999999999+1",false,0},{"1/0",false,0},{"1+2+3",false,0},{"1++2",false,0},{"",false,0},{"1",false,0},{"1+",false,0},{"a+1",false,0},{"1+2x",false,0},{"1 2+3",false,0},{"0001+002",true,3}};
    for (auto c : cases) {
        int result = 12345;
        assert(Calculator::evaluate(c.expr, result) == c.ok);
        assert(result == (c.ok ? c.value : 12345));
    }
    std::printf("%zu cases passed\n", sizeof(cases) / sizeof(cases[0]));
}
