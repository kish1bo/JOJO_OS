#include "console.h"
#include "kernel.h"
#include <exception>

int main() {
    Console::init();

    do {
        Kernel kernel;
        g_kernel = &kernel;
        kernel.boot();
        try {
            kernel.run();
        } catch (const std::exception& e) {
            Console::errormsg("FATAL", e.what());
        }
        if (!kernel.shouldRestart()) break;
        Console::clear();
        Console::println("Restarting JOJO...");
    } while (true);

    return 0;
}