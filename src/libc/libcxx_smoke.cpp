#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <vector>

struct Polymorphic {
    virtual ~Polymorphic() = default;
};

struct Concrete final : Polymorphic {};

int main(int argc, char** argv)
{
    std::vector<int> values{7, 1, 4, 2};
    std::sort(values.begin(), values.end());

    const std::string name = "zanop";
    Concrete concrete;
    Polymorphic* polymorphic = &concrete;
    if (typeid(*polymorphic) != typeid(Concrete) ||
        dynamic_cast<Concrete*>(polymorphic) != &concrete)
        return 1;

    try {
        throw std::runtime_error("libc++ exception");
    } catch (const std::runtime_error& error) {
        if (name != "zanop" || values.front() != 1 ||
            values.back() != 7 || std::string(error.what()) != "libc++ exception")
            return 1;
    }

    std::cout << "libc++ C++17 runtime ok\n";
    // What the shell's `run` passed on, checked by the boot self-test.
    for (int i = 1; i < argc; ++i)
        std::cout << "argv[" << i << "]=" << argv[i] << '\n';
    if (const char* pwd = std::getenv("PWD"))
        std::cout << "PWD=" << pwd << '\n';
    return 0;
}
