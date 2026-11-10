#include "nix/util/current-process.hh"
#include "nix/util/environment-variables.hh"
#include "nix/util/error.hh"
#include "nix/util/system-error.hh"
#include "nix/util/logging.hh"

#include "unix/current-process-private.hh"

#include <algorithm>
#include <cmath>

#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

namespace nix {

std::chrono::microseconds getCpuUserTime()
{
    struct rusage buf;

    if (getrusage(RUSAGE_SELF, &buf) != 0) {
        throw SysError("failed to get CPU time");
    }

    std::chrono::seconds seconds(buf.ru_utime.tv_sec);
    std::chrono::microseconds microseconds(buf.ru_utime.tv_usec);

    return seconds + microseconds;
}

size_t unix::savedStackSize = 0;

void ensureStackSizeAtLeast(size_t stackSize)
{
    using namespace nix::unix;

    struct rlimit limit;
    if (getrlimit(RLIMIT_STACK, &limit) == 0 && static_cast<size_t>(limit.rlim_cur) < stackSize) {
        savedStackSize = limit.rlim_cur;
        if (limit.rlim_max < static_cast<rlim_t>(stackSize)) {
            if (getEnv("_NIX_TEST_NO_ENVIRONMENT_WARNINGS") != "1") {
                logger->log(
                    lvlWarn,
                    HintFmt(
                        "Stack size hard limit is %1%, which is less than the desired %2%. If possible, increase the hard limit, e.g. with 'ulimit -Hs %3%'.",
                        limit.rlim_max,
                        stackSize,
                        stackSize / 1024)
                        .str());
            }
        }
        auto requestedSize = std::min(static_cast<rlim_t>(stackSize), limit.rlim_max);
        limit.rlim_cur = requestedSize;
        if (setrlimit(RLIMIT_STACK, &limit) != 0) {
            logger->log(
                lvlError,
                HintFmt(
                    "Failed to increase stack size from %1% to %2% (desired: %3%, maximum allowed: %4%): %5%",
                    unix::savedStackSize,
                    requestedSize,
                    stackSize,
                    limit.rlim_max,
                    std::strerror(errno))
                    .str());
        }
    }
}

namespace {

/**
 * The alternate signal stack of a thread, allocated by
 * `ensureSignalStack()`. It has a guard page on either side: the lower
 * one turns an overflow of the signal stack into a crash rather than
 * memory corruption, and both keep crash reporters (which capture a
 * thread's stack from the stack pointer to the end of its mapping,
 * including adjacent readable mappings) from capturing unrelated
 * memory when the stack pointer of the crashed thread is unusable.
 */
struct SignalStack
{
    /**
     * The size of the stack, without the guard pages: 64 KiB (like
     * Sentry's signal stack), or the size recommended by the C
     * library, if that's bigger. The latter is a multiple of the size
     * of the kernel's signal frame, which depends on the CPU's register
     * state, e.g. it's more than 64 KiB on arm64 with the largest
     * streaming vector length of SME.
     */
    static size_t getSize()
    {
        static const size_t size = []() {
            size_t size = 64 * 1024;
#ifdef _SC_SIGSTKSZ
            if (auto n = sysconf(_SC_SIGSTKSZ); n > 0)
                size = std::max(size, static_cast<size_t>(n));
#endif
            size_t pageSize = getpagesize();
            return (size + pageSize - 1) / pageSize * pageSize;
        }();
        return size;
    }

    /**
     * The start of the mapping, i.e. of the lower guard page.
     */
    char * mem = nullptr;

    ~SignalStack()
    {
        if (!mem)
            return;
        size_t pageSize = getpagesize();
        /* Stop using the stack before unmapping it, unless something
           else has replaced it in the meantime. */
        stack_t ss{}, old{};
        ss.ss_flags = SS_DISABLE;
        if (sigaltstack(&ss, &old) == 0 && old.ss_sp != mem + pageSize)
            sigaltstack(&old, nullptr);
        munmap(mem, getSize() + 2 * pageSize);
    }
};

thread_local SignalStack signalStack;

} // namespace

void ensureSignalStack()
{
    size_t pageSize = getpagesize();

    if (!signalStack.mem) {
        auto mem = static_cast<char *>(
            mmap(nullptr, SignalStack::getSize() + 2 * pageSize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (mem == MAP_FAILED)
            throw SysError("allocating the alternate signal stack");
        if (mprotect(mem + pageSize, SignalStack::getSize(), PROT_READ | PROT_WRITE) != 0) {
            SysError error("allocating the alternate signal stack");
            munmap(mem, SignalStack::getSize() + 2 * pageSize);
            throw error;
        }
        signalStack.mem = mem;
    }

    stack_t ss{};
    ss.ss_sp = signalStack.mem + pageSize;
    ss.ss_size = SignalStack::getSize();
    ss.ss_flags = 0;
    if (sigaltstack(&ss, nullptr) != 0)
        throw SysError("setting the alternate signal stack");
}

} // namespace nix
