#include "../src/gui/proc.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

using o2n::gui::Process;
using namespace std::chrono_literals;

static void require(bool ok, const char* what)
{
    if (!ok) {
        std::cerr << "FAIL: " << what << '\n';
        std::exit(1);
    }
}

int main(int argc, char** argv)
{
    if (argc > 1) {
        if (std::string(argv[1]) == "sleep") {
            std::cout << "ready" << std::endl;
            std::this_thread::sleep_for(10s);
            return 0;
        }
#ifdef _WIN32
        if (std::string(argv[1]) == "descendant") {
            std::string cmd = std::string("\"") + argv[0] + "\" sleep";
            STARTUPINFOA si = {};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi = {};
            if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0,
                                nullptr, nullptr, &si, &pi)) {
                return 2;
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            std::cout << "ready" << std::endl;
            return 0;
        }
#else
        if (std::string(argv[1]) == "stubborn" || std::string(argv[1]) == "descendant") {
            std::signal(SIGTERM, SIG_IGN);
            if (std::string(argv[1]) == "descendant" && fork() > 0) {
                std::cout << "ready" << std::endl;
                return 0;
            }
            if (std::string(argv[1]) == "stubborn") {
                std::cout << "ready" << std::endl;
            }
            std::this_thread::sleep_for(10s);
            return 0;
        }
#endif
        return 23;
    }
    const std::vector<std::string> sleeping{argv[0], "sleep"};
    const std::vector<std::string> exiting{argv[0], "exit"};
    std::string error, line;
    {
        Process p;
        p.stop();
        require(p.start(sleeping, {}, error), "start after stop");
        auto start = std::chrono::steady_clock::now();
        p.wait();
        require(std::chrono::steady_clock::now() - start < 3s, "startup cancellation");
    }
    for (int i = 0; i < 30; ++i) {
        Process p;
        bool started = false;
        std::thread starter([&] { started = p.start(sleeping, {}, error); });
        p.stop();
        starter.join();
        require(started, "concurrent start");
        auto start = std::chrono::steady_clock::now();
        p.wait();
        require(std::chrono::steady_clock::now() - start < 3s, "concurrent startup cancellation");
    }
    {
        Process p;
        require(p.start(sleeping, {}, error), "start sleeping child");
        require(p.readLine(line) && line == "ready", "read child output");
        std::atomic<bool> done{false};
        std::thread waiter([&] { p.wait(); done = true; });
        std::this_thread::sleep_for(50ms);
        auto start = std::chrono::steady_clock::now();
        p.stop();
        waiter.join();
        require(done && std::chrono::steady_clock::now() - start < 3s, "stop while waiting");
    }
    for (int i = 0; i < 100; ++i) {
        Process p;
        require(p.start(exiting, {}, error), "start short child");
        std::thread stopper([&] {
            if (i % 2 == 0) {
                std::this_thread::sleep_for(15ms);
            }
            for (int j = 0; j < 10; ++j) {
                p.stop();
                std::this_thread::yield();
            }
        });
        p.wait();
        stopper.join();
        p.stop();
    }
    {
        Process p;
        require(p.start(exiting, {}, error), "start normal child");
        require(p.wait() == 23, "normal exit status");
        p.stop();
    }
#ifdef _WIN32
    for (const char* mode : {"descendant"}) {
#else
    for (const char* mode : {"stubborn", "descendant"}) {
#endif
        Process p;
        require(p.start({argv[0], mode}, {}, error), "start resistant child");
        require(p.readLine(line) && line == "ready", "resistant child ready");
        std::thread reader([&] { while (p.readLine(line)) {} p.wait(); });
        auto start = std::chrono::steady_clock::now();
        p.stop();
        reader.join();
        require(std::chrono::steady_clock::now() - start < 3s, "bounded pipe cancellation");
    }
    std::cout << "GUI process lifecycle tests passed\n";
}
